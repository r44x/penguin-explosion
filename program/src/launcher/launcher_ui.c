/* The launcher's state and navigation (launcher_ui.h); the drawing is in launcher_draw.c. */
#include "launcher/launcher_ui.h"

#include "ui/ui_image.h"
#include "ui/ui_prompts.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Copies src, cut to fit (a copy loop rather than snprintf, which GCC flags when it may cut) */
static void copy(char *dst, size_t cap, const char *src)
{
    size_t n = 0;
    if (cap == 0) return;
    while (src && src[n] && n + 1 < cap) {
        dst[n] = src[n];
        n++;
    }
    dst[n] = 0;
}

/* Appends src to dst, cut to fit */
static void append(char *dst, size_t cap, const char *src)
{
    size_t n = strlen(dst);
    if (n < cap) copy(dst + n, cap - n, src);
}

const char *lnc_state_label(int state)
{
    static const char *const names[LV_STATES] = {"Ready", "Not recompiled", "Recompiling", "Can't recompile", "Not found"};
    return state >= 0 && state < LV_STATES ? names[state] : "?";
}

const char *lnc_entry_state_label(const lv_entry *e, int state)
{
    static const char *const names[LV_STATES] = {"Imported", "Not imported", "Importing", "Can't import", "Not found"};
    if (!e || !e->addon) return lnc_state_label(state);
    return state >= 0 && state < LV_STATES ? names[state] : "?";
}

const lv_entry *lnc_find(const lnc *l, const char *id)
{
    for (int i = 0; id && i < l->nentries; i++)
        if (strcmp(l->entries[i].id, id) == 0) return &l->entries[i];
    return NULL;
}

bool lnc_is_generic(const lnc *l, const lv_entry *e) { return l->generic && e == &l->entries[0]; }

uint32_t lnc_state_color(int state)
{
    static const uint32_t colors[LV_STATES] = {0x4ADE80, 0xF5C542, 0x60A5FA, 0xF87171, 0xF87171};
    return state >= 0 && state < LV_STATES ? colors[state] : 0x8A93A3;
}

void lnc_init(lnc *l, const ov_def *def, config *cfg, const launcher_provider *prov)
{
    memset(l, 0, sizeof *l);
    l->def = def;
    l->cfg = cfg;
    l->prov = prov;
    l->scanning = true;
    l->family = UIP_FAMILY_KEYBOARD;
    l->scale = 1;
    l->dirty = true;
    l->hover_kind = -1;
    l->ring = true;   /* the boards: the first cartridge in focus */
}

static void drop_pics(lnc *l)
{
    for (int i = 0; i < LV_MAX_ENTRIES; i++) {
        free(l->pics[i].rgba);
        memset(&l->pics[i], 0, sizeof l->pics[i]);
    }
}

void lnc_free(lnc *l) { drop_pics(l); }

int lnc_state(const lnc *l, const lv_entry *e)
{
    if (l->busy_id[0] && strcmp(l->busy_id, e->id) == 0) return LV_RECOMPILING;
    return e->state;
}

const lv_entry *lnc_current(const lnc *l)
{
    if (l->sel < 0 || l->sel >= l->ncarts) return NULL;
    return &l->entries[l->carts[l->sel].shown];
}

static void pick_key(const lv_entry *e, char *out, size_t cap) { snprintf(out, cap, "launcher_pick_%s", e->release); }

/* Adds each item of a ", " list to out, once: "America, Europe" and "Japan" make "America, Europe, Japan". */
static void add_items(char *out, size_t cap, const char *list)
{
    while (list && *list) {
        size_t n = strcspn(list, ","), have = strlen(out);
        char item[64];
        snprintf(item, sizeof item, "%.*s", (int)n, list);
        if (item[0]) {
            bool dup = false;
            for (const char *p = out; *p;) {
                size_t m = strcspn(p, ",");
                dup |= m == strlen(item) && strncmp(p, item, m) == 0;
                p += m;
                while (*p == ',' || *p == ' ') p++;
            }
            if (!dup) snprintf(out + have, cap - have, "%s%s", have ? ", " : "", item);
        }
        list += n;
        while (*list == ',' || *list == ' ') list++;
    }
}

/* No game found: one cartridge for the game, with what it accepts, before the add-ons (already in
   entries[0..count-1], moved up one). */
static void make_generic(lnc *l, const lv_entry *in, int n, int count)
{
    lv_entry *g = &l->entries[0];
    if (count > LV_MAX_ENTRIES - 1) count = LV_MAX_ENTRIES - 1;
    if (l->ncarts > count) l->ncarts = count;
    memmove(&l->entries[1], &l->entries[0], (size_t)count * sizeof l->entries[0]);
    memmove(&l->carts[1], &l->carts[0], (size_t)l->ncarts * sizeof l->carts[0]);
    for (int i = 1; i <= l->ncarts; i++) {
        l->carts[i].first++;
        l->carts[i].shown++;
    }
    const char *title = l->def->lnc_title[0] ? l->def->lnc_title : l->def->game;
    memset(g, 0, sizeof *g);
    copy(g->name, sizeof g->name, title);
    g->state = LV_NOT_FOUND;
    g->pic_w = n > 0 ? in[0].pic_w : 1;
    g->pic_h = n > 0 ? in[0].pic_h : 1;
    for (int i = 0; i < n; i++) {
        if (in[i].addon) continue;
        add_items(g->region, sizeof g->region, in[i].region);
        add_items(g->format, sizeof g->format, in[i].format);
    }
    snprintf(g->problem, sizeof g->problem, "Put your dump of %s in the games folder.", title);
    l->nentries = count + 1;
    l->ncarts++;
    l->carts[0].first = l->carts[0].shown = 0;
    l->carts[0].count = 1;
    l->generic = true;
}

void lnc_set_entries(lnc *l, const lv_entry *in, int n)
{
    char sel_release[48];
    bool used[LV_MAX_ENTRIES];
    int count = 0;
    const lv_entry *cur = lnc_current(l);
    /* the selection follows the release across scans, else the ini's */
    copy(sel_release, sizeof sel_release, cur ? cur->release : config_get(l->cfg, "launcher_selected", ""));
    if (n > LV_MAX_ENTRIES) n = LV_MAX_ENTRIES;
    drop_pics(l);
    memset(used, 0, sizeof used);
    l->ncarts = 0;
    l->generic = false;
    /* a version not found has no cartridge (the user, 2026-12-06: most players have one version) */
    for (int i = 0; i < n; i++) used[i] = in[i].state == LV_NOT_FOUND;
    /* releases in the provider's order; within one, the newest first */
    for (int i = 0; i < n; i++) {
        lnc_cart *c;
        char key[96];
        const char *pick;
        if (used[i]) continue;
        c = &l->carts[l->ncarts++];
        c->first = count;
        c->count = 0;
        for (;;) {
            int best = -1;
            for (int j = i; j < n; j++)
                if (!used[j] && strcmp(in[j].release, in[i].release) == 0 && (best < 0 || in[j].order > in[best].order))
                    best = j;
            if (best < 0) break;
            used[best] = true;
            l->entries[count++] = in[best];
            c->count++;
        }
        c->shown = c->first;
        pick_key(&l->entries[c->first], key, sizeof key);
        pick = config_get(l->cfg, key, "");
        for (int k = c->first; k < c->first + c->count; k++)
            if (pick[0] && strcmp(l->entries[k].id, pick) == 0) c->shown = k;
    }
    l->nentries = count;
    {
        bool game = false;   /* add-ons alone: the generic cartridge first, so the game still asks for its dump */
        for (int i = 0; i < count; i++) game |= !l->entries[i].addon;
        if (!game) make_generic(l, in, n, count);
    }
    count = l->nentries;
    for (int i = 0; i < count; i++) copy(l->pics[i].path, sizeof l->pics[i].path, l->entries[i].picture);
    l->sel = 0;
    for (int i = 0; i < l->ncarts; i++)
        if (strcmp(l->entries[l->carts[i].shown].release, sel_release) == 0) l->sel = i;
    l->scanning = false;
    l->follow = true;
    l->dd_open = false;
    lnc_build_actions(l);
    l->dirty = true;
}

void lnc_build_actions(lnc *l)
{
    const lv_entry *e = lnc_current(l);
    int n = 0, st;
    const char *extra;
    l->nacts = 0;
    if (!e) return;
    st = lnc_state(l, e);
    if (e->addon) {   /* Import, once; nothing to play */
        if (st == LV_NOT_RECOMPILED) l->acts[n++].kind = LNA_RECOMPILE;
        else if (st == LV_RECOMPILING) l->acts[n++].kind = LNA_BUSY;
        else if (st != LV_READY) l->acts[n++].kind = LNA_OPEN_GAMES;
        l->nacts = n;
        l->act = 0;
        if (l->zone == 1 && n == 0) l->zone = 0;
        return;
    }
    switch (st) {
    case LV_READY: l->acts[n++].kind = LNA_PLAY; break;
    case LV_NOT_RECOMPILED: l->acts[n++].kind = LNA_RECOMPILE; break;
    case LV_RECOMPILING: l->acts[n++].kind = LNA_BUSY; break;
    default: l->acts[n++].kind = LNA_OPEN_GAMES; break;
    }
    if (st != LV_RECOMPILING && l->carts[l->sel].count > 1) l->acts[n++].kind = LNA_VERSION;
    if (st == LV_READY)
        for (int i = 0; i < l->def->lnc_nactions && n < LNC_MAX_ACTIONS - 1; i++) {
            const ov_row *r = ov_def_find_id(l->def, l->def->lnc_actions[i]);
            if (!r) continue;
            l->acts[n].kind = LNA_OPTION;
            l->acts[n++].row = r;
        }
    extra = l->prov && l->prov->extra_label && !lnc_is_generic(l, e) ? l->prov->extra_label(l->prov->user, e) : NULL;
    if (st != LV_RECOMPILING && extra && extra[0] && n < LNC_MAX_ACTIONS) l->acts[n++].kind = LNA_EXTRA;
    l->nacts = n;
    if (l->act >= n) l->act = n - 1;
    if (l->act < 0) l->act = 0;
}

bool lnc_action_enabled(const lnc *l, int i)
{
    int k;
    if (i < 0 || i >= l->nacts) return false;
    k = l->acts[i].kind;
    if (k == LNA_BUSY) return false;
    /* one recompilation at a time, and no playing while one runs */
    if ((k == LNA_PLAY || k == LNA_RECOMPILE) && l->busy_id[0]) return false;
    return true;
}

int lnc_action_choices(const lnc *l, int i, ov_choice *out, int cap)
{
    int n = 0;
    if (i < 0 || i >= l->nacts) return 0;
    if (l->acts[i].kind == LNA_VERSION) {
        const lnc_cart *c = &l->carts[l->sel];
        for (int k = c->first; k < c->first + c->count && n < cap; k++, n++) {
            const lv_entry *e = &l->entries[k];
            copy(out[n].label, sizeof out[n].label, e->version);   /* the version, a middle dot and the format, cut to fit */
            append(out[n].label, sizeof out[n].label, " \xC2\xB7 ");
            append(out[n].label, sizeof out[n].label, e->format);
            copy(out[n].value, sizeof out[n].value, e->id);
        }
    } else if (l->acts[i].kind == LNA_OPTION) {
        const ov_row *r = l->acts[i].row;
        for (int k = 0; k < r->nchoices && n < cap; k++, n++) out[n] = r->choices[k];
    }
    return n;
}

static const char *option_value(const lnc *l, const ov_row *r) { return config_get(l->cfg, r->ini, r->def); }

void lnc_action_value(const lnc *l, int i, char *out, size_t cap)
{
    out[0] = 0;
    if (i < 0 || i >= l->nacts) return;
    if (l->acts[i].kind == LNA_VERSION) {
        const lv_entry *e = lnc_current(l);
        if (e) copy(out, cap, e->version);
    } else if (l->acts[i].kind == LNA_OPTION) {
        const ov_row *r = l->acts[i].row;
        const char *v = option_value(l, r);
        copy(out, cap, v);
        for (int k = 0; k < r->nchoices; k++)
            if (strcmp(r->choices[k].value, v) == 0) copy(out, cap, r->choices[k].label);
    }
}

static void select_cart(lnc *l, int i)
{
    if (i < 0 || i >= l->ncarts) return;
    if (i != l->sel) {
        l->sel = i;
        l->act = 0;
        config_set(l->cfg, "launcher_selected", l->entries[l->carts[i].shown].release);
        l->save = true;
    }
    l->follow = true;
    lnc_build_actions(l);
    l->dirty = true;
}

static void request(lnc *l, int what)
{
    const lv_entry *e = lnc_current(l);
    l->request = what;
    copy(l->request_id, sizeof l->request_id, e ? e->id : "");
}

static void open_dropdown(lnc *l, int i)
{
    char cur[96];
    int k = l->acts[i].kind;
    l->dd_count = lnc_action_choices(l, i, l->dd_items, LNC_MAX_LIST);
    if (l->dd_count == 0) return;
    l->dd_open = true;
    l->dd_act = i;
    l->dd_sel = 0;
    l->dd_scroll = -1;
    if (k == LNA_VERSION) {
        const lv_entry *e = lnc_current(l);
        copy(cur, sizeof cur, e ? e->id : "");
    } else {
        copy(cur, sizeof cur, option_value(l, l->acts[i].row));
    }
    for (int j = 0; j < l->dd_count; j++)
        if (strcmp(l->dd_items[j].value, cur) == 0) l->dd_sel = j;
}

static void set_option(lnc *l, const ov_row *r, const char *value)
{
    config_set(l->cfg, r->ini, value);
    l->save = true;
}

static void dropdown_pick(lnc *l, int j)
{
    int i = l->dd_act;
    l->dd_open = false;
    if (j < 0 || j >= l->dd_count || i < 0 || i >= l->nacts) return;
    if (l->acts[i].kind == LNA_VERSION) {
        lnc_cart *c = &l->carts[l->sel];
        for (int k = c->first; k < c->first + c->count; k++)
            if (strcmp(l->entries[k].id, l->dd_items[j].value) == 0) {
                char key[96];
                c->shown = k;
                pick_key(&l->entries[k], key, sizeof key);
                config_set(l->cfg, key, l->entries[k].id);
                l->save = true;
            }
        lnc_build_actions(l);
        /* the Version dropdown keeps the focus, wherever the new state puts it */
        for (int k = 0; k < l->nacts; k++)
            if (l->acts[k].kind == LNA_VERSION) l->act = k;
    } else if (l->acts[i].kind == LNA_OPTION) {
        set_option(l, l->acts[i].row, l->dd_items[j].value);
    }
}

static void activate(lnc *l, int i)
{
    const ov_row *r;
    if (!lnc_action_enabled(l, i)) return;
    switch (l->acts[i].kind) {
    case LNA_PLAY: request(l, LNR_PLAY); break;
    case LNA_RECOMPILE: request(l, LNR_PREPARE); break;
    case LNA_OPEN_GAMES: request(l, LNR_OPEN_GAMES); break;
    case LNA_EXTRA: request(l, LNR_EXTRA); break;
    case LNA_VERSION: open_dropdown(l, i); break;
    case LNA_OPTION:
        r = l->acts[i].row;
        if (r->type == OVR_DROPDOWN) {
            open_dropdown(l, i);
        } else if (r->nchoices > 0) {
            /* a segmented choice in the action row: Enter steps to the next value */
            const char *v = option_value(l, r);
            int k = 0;
            for (int j = 0; j < r->nchoices; j++)
                if (strcmp(r->choices[j].value, v) == 0) k = (j + 1) % r->nchoices;
            set_option(l, r, r->choices[k].value);
        }
        break;
    default: break;
    }
}

void lnc_ask_quit(lnc *l)
{
    l->dd_open = false;
    l->dlg = true;
    l->dlg_focus = 0;   /* Cancel, as the overlay's confirmations */
    l->dirty = true;
}

void lnc_nav(lnc *l, int nav)
{
    bool move = nav == LNN_LEFT || nav == LNN_RIGHT || nav == LNN_UP || nav == LNN_DOWN;
    l->dirty = true;
    /* after a click the ring is hidden: the first arrow only shows where the focus is */
    if (!l->ring) {
        l->ring = true;
        if (move && !l->dd_open) return;
    }
    if (l->dlg) {
        if (nav == LNN_LEFT || nav == LNN_RIGHT) l->dlg_focus ^= 1;
        else if (nav == LNN_BACK) l->dlg = false;
        else if (nav == LNN_OK) {
            l->dlg = false;
            if (l->dlg_focus) l->request = LNR_QUIT;
        }
        return;
    }
    if (l->dd_open) {
        if (nav == LNN_UP && l->dd_sel > 0) l->dd_sel--;
        else if (nav == LNN_DOWN && l->dd_sel < l->dd_count - 1) l->dd_sel++;
        else if (nav == LNN_OK) dropdown_pick(l, l->dd_sel);
        else if (nav == LNN_BACK) l->dd_open = false;
        return;
    }
    if (nav == LNN_BACK) { lnc_ask_quit(l); return; }
    lnc_build_actions(l);
    if (l->zone == 0) {
        if (nav == LNN_LEFT) select_cart(l, l->sel - 1);
        else if (nav == LNN_RIGHT) select_cart(l, l->sel + 1);
        else if (nav == LNN_DOWN && l->nacts > 0) { l->zone = 1; l->act = 0; }
        else if (nav == LNN_OK && l->nacts > 0) activate(l, 0);   /* the cartridge's main action */
    } else {
        if (nav == LNN_LEFT && l->act > 0) l->act--;
        else if (nav == LNN_RIGHT && l->act < l->nacts - 1) l->act++;
        else if (nav == LNN_UP) l->zone = 0;
        else if (nav == LNN_OK) activate(l, l->act);
    }
}

void lnc_focus(lnc *l, int cart, int action)
{
    select_cart(l, cart);
    l->save = false;
    lnc_build_actions(l);
    l->zone = action >= 0 && l->nacts > 0 ? 1 : 0;
    l->act = action >= 0 ? (action < l->nacts ? action : l->nacts - 1) : 0;
    l->dirty = true;
}

void lnc_input_device(lnc *l, int family)
{
    if (family != l->family) l->dirty = true;
    l->family = family;
}

void lnc_set_busy(lnc *l, const char *id, float progress, const char *what)
{
    const char *was = l->busy_id;
    if (strcmp(was, id ? id : "") != 0 || progress != l->progress || strcmp(l->progress_text, what ? what : "") != 0)
        l->dirty = true;
    copy(l->busy_id, sizeof l->busy_id, id);
    l->progress = progress < 0 ? 0 : progress > 1 ? 1 : progress;
    copy(l->progress_text, sizeof l->progress_text, what);
    lnc_build_actions(l);
}

void lnc_set_scan_progress(lnc *l, float progress, const char *what)
{
    progress = progress < 0 ? 0 : progress > 1 ? 1 : progress;
    if (progress != l->scan_progress || strcmp(l->scan_text, what ? what : "") != 0) l->dirty = true;
    l->scan_progress = progress;
    copy(l->scan_text, sizeof l->scan_text, what);
}

void lnc_set_note(lnc *l, const char *id, const char *text)
{
    copy(l->note_id, sizeof l->note_id, text && text[0] ? id : "");
    copy(l->note, sizeof l->note, text);
    l->dirty = true;
}

int lnc_take_request(lnc *l, char *id, size_t cap)
{
    int r = l->request;
    if (id) copy(id, cap, l->request_id);
    l->request = LNR_NONE;
    return r;
}

/* ---- the mouse ----------------------------------------------------------------------------- */

void lnc_add_hit(lnc *l, int kind, int a, float x, float y, float w, float h)
{
    if (l->nhits >= LNC_MAX_HITS) return;
    l->hits[l->nhits].x = x;
    l->hits[l->nhits].y = y;
    l->hits[l->nhits].w = w;
    l->hits[l->nhits].h = h;
    l->hits[l->nhits].kind = kind;
    l->hits[l->nhits].a = a;
    l->nhits++;
}

/* The topmost hit under a point (later hits are drawn over earlier ones). */
static const lnc_hit *hit_at(const lnc *l, float x, float y)
{
    for (int i = l->nhits - 1; i >= 0; i--) {
        const lnc_hit *h = &l->hits[i];
        if (x >= h->x && y >= h->y && x < h->x + h->w && y < h->y + h->h) return h;
    }
    return NULL;
}

void lnc_mouse_move(lnc *l, float x, float y)
{
    const lnc_hit *h;
    l->mx = x;
    l->my = y;
    h = hit_at(l, x, y);
    /* what's under the mouse gets a brighter background; the focus (the ring) moves only with a
       click or a key (the user, 2026-12-06) */
    {
        int kind = h ? h->kind : -1, a = h ? h->a : 0;
        if (kind != l->hover_kind || a != l->hover_a) {
            l->hover_kind = kind;
            l->hover_a = a;
            l->dirty = true;
        }
    }
    /* an open list's highlight is its own hover */
    if (h && l->dd_open && h->kind == LNH_DD_ITEM && h->a != l->dd_sel) {
        l->dd_sel = h->a;
        l->dirty = true;
    }
}

bool lnc_hovered(const lnc *l, int kind, int a)
{
    if (l->hover_kind != kind || l->hover_a != a) return false;
    if (l->dlg) return kind == LNH_DIALOG_BUTTON;   /* under the dialog, only its buttons */
    return !l->dd_open || kind == LNH_DD_ITEM;
}

void lnc_mouse_click(lnc *l, float x, float y)
{
    const lnc_hit *h = hit_at(l, x, y);
    int kind = h ? h->kind : -1, a = h ? h->a : 0;
    l->dirty = true;
    l->ring = false;   /* a click hides the focus ring until a key or a pad */
    if (l->dlg) {
        if (kind == LNH_DIALOG_BUTTON) {
            l->dlg = false;
            if (a) l->request = LNR_QUIT;
        }
        return;
    }
    if (l->dd_open) {
        if (kind == LNH_DD_ITEM) dropdown_pick(l, a);
        else if (kind != LNH_DD_LIST) l->dd_open = false;
        if (kind != LNH_ACTION || a == l->dd_act) return;   /* a click on another dropdown opens it */
    }
    if (kind == LNH_CART) {
        select_cart(l, a);
        l->zone = 0;
    } else if (kind == LNH_ACTION && a < l->nacts) {
        l->zone = 1;
        l->act = a;
        activate(l, a);
    } else if (kind == LNH_CLOSE) {
        lnc_ask_quit(l);
    }
}

void lnc_mouse_wheel(lnc *l, float dy)
{
    if (l->dd_open) {
        l->dd_scroll -= dy;
        if (l->dd_scroll < 0) l->dd_scroll = 0;
    } else {
        l->shelf_scroll -= dy * 60;   /* clamped when drawn */
    }
    l->dirty = true;
}
