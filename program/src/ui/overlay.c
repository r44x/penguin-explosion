/* The overlay's state and input: values (live, pending, committed), the visible rows, navigation,
   players, dropdowns, confirmations and rebinding. Drawing is in overlay_draw.c. */
#include "ui/overlay_internal.h"

#include "ui/ui_prompts.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Copies src, cut to fit (a copy loop rather than snprintf, which GCC flags when it may cut) */
static void scopy(char *dst, size_t cap, const char *src)
{
    size_t n = 0;
    if (cap == 0) return;
    while (src && src[n] && n + 1 < cap) {
        dst[n] = src[n];
        n++;
    }
    dst[n] = 0;
}

/* Appends s to dst, stopping at the end of the buffer. */
static void scat(char *dst, size_t cap, const char *s)
{
    size_t n = strlen(dst);
    while (*s && n + 1 < cap) dst[n++] = *s++;
    dst[n] = 0;
}

/* ---- values ------------------------------------------------------------------------------- */

void ov_row_key(const overlay *o, const ov_row *r, int player, int col, char *out, size_t cap)
{
    (void)o;
    if (r->type == OVR_BINDING) snprintf(out, cap, "p%d_%s_%s", player + 1, col ? "pad" : "key", r->id);
    else if (r->per_player) snprintf(out, cap, "p%d_%s", player + 1, r->ini);
    else snprintf(out, cap, "%s", r->ini);
}

/* Keyboard defaults are player 1's only: two players can't share a keyboard key. */
static const char *row_default(const ov_row *r, int player, int col)
{
    if (r->type == OVR_BINDING) return col ? r->pad_def : player == 0 ? r->key_def : "";
    /* "auto" (keyboard and every controller) is player 1's alone: a new player starts with none */
    if (player > 0 && strcmp(r->source, "input_devices") == 0 && strcmp(r->def, "auto") == 0) return "none";
    return r->def;
}

static int find_pending(const overlay *o, const char *key)
{
    for (int i = 0; i < o->npending; i++)
        if (strcmp(o->pending[i].key, key) == 0) return i;
    return -1;
}

static void drop_pending(overlay *o, int i)
{
    memmove(&o->pending[i], &o->pending[i + 1], (size_t)(o->npending - i - 1) * sizeof *o->pending);
    o->npending--;
}

static void put_pending(overlay *o, const char *key, const char *value)
{
    int i = find_pending(o, key);
    if (i < 0) {
        if (o->npending == o->cap_pending) {
            int cap = o->cap_pending ? o->cap_pending * 2 : 16;
            ov_kv *p = realloc(o->pending, (size_t)cap * sizeof *p);
            if (!p) return;
            o->pending = p;
            o->cap_pending = cap;
        }
        i = o->npending++;
        scopy(o->pending[i].key, sizeof o->pending[i].key, key);
    }
    scopy(o->pending[i].val, sizeof o->pending[i].val, value);
}

const char *ov_row_value(const overlay *o, const ov_row *r, int player, int col)
{
    char key[96];
    int i;
    ov_row_key(o, r, player, col, key, sizeof key);
    if ((i = find_pending(o, key)) >= 0) return o->pending[i].val;
    return config_get(o->cfg, key, row_default(r, player, col));
}

const char *overlay_value(const overlay *o, const char *key)
{
    int i = find_pending(o, key), player = 0;
    const ov_row *r;
    const char *v;
    if (i >= 0) return o->pending[i].val;
    if ((v = config_get(o->cfg, key, NULL)) != NULL) return v;
    if ((r = ov_def_find_ini(o->def, key, &player)) == NULL) return "";
    {
        /* player is 1-based here (0: not a per-player key) */
        const char *rest = strchr(key, '_');
        bool pad = r->type == OVR_BINDING && rest && strncmp(rest + 1, "pad_", 4) == 0;
        return row_default(r, player > 0 ? player - 1 : 0, pad);
    }
}

int overlay_players(const overlay *o) { return o->players; }
bool overlay_has_pending(const overlay *o) { return o->npending > 0; }

static void commit(overlay *o, const char *key, const char *value)
{
    config_set(o->cfg, key, value);
    if (o->host.apply) o->host.apply(o->host.user, key, value);
    o->save = true;
}

static void rebuild_vis(overlay *o, bool keep);

static void set_value(overlay *o, const ov_row *r, int player, int col, const char *value)
{
    char key[96], val[96];
    int i;
    scopy(val, sizeof val, value);   /* value may point into the pending list */
    ov_row_key(o, r, player, col, key, sizeof key);
    i = find_pending(o, key);
    if (r->live) {
        if (i >= 0) drop_pending(o, i);
        commit(o, key, val);
    } else if (strcmp(config_get(o->cfg, key, row_default(r, player, col)), val) == 0) {
        if (i >= 0) drop_pending(o, i);   /* back to what is in effect: nothing to apply */
    } else {
        put_pending(o, key, val);
    }
    o->dirty = true;
    rebuild_vis(o, true);   /* a visible_if may depend on it */
}

static void apply_pending(overlay *o)
{
    for (int i = 0; i < o->npending; i++) commit(o, o->pending[i].key, o->pending[i].val);
    o->npending = 0;
    o->dirty = true;
    rebuild_vis(o, true);
}

bool ov_tab_pending(const overlay *o, int tab)
{
    for (int i = 0; i < o->npending; i++) {
        const ov_row *r = ov_def_find_ini(o->def, o->pending[i].key, NULL);
        if (r && r->tab == tab) return true;
    }
    return false;
}

/* ---- choices ------------------------------------------------------------------------------ */

static const ov_row *prompts_row(const overlay *o)
{
    for (int i = 0; i < o->def->nrows; i++)
        if (strcmp(o->def->rows[i].source, "prompt_families") == 0) return &o->def->rows[i];
    return NULL;
}

int ov_row_choices(const overlay *o, const ov_row *r, int player, ov_choice *out, int cap)
{
    int n = 0;
    if (strcmp(r->source, "prompt_families") == 0) {
        scopy(out[n].label, sizeof out[n].label, "Auto");
        scopy(out[n].value, sizeof out[n].value, "auto");
        n++;
        for (int f = UIP_FAMILY_XBOX; f < UIP_FAMILIES && n < cap; f++, n++) {
            scopy(out[n].label, sizeof out[n].label, uip_family_names[f]);
            scopy(out[n].value, sizeof out[n].value, uip_family_ids[f]);
        }
        return n;
    }
    if (r->source[0] && o->host.list && (n = o->host.list(o->host.user, r->source, player, out, cap)) > 0) return n;
    for (n = 0; n < r->nchoices && n < cap; n++) out[n] = r->choices[n];
    return n;
}

static int choice_index(const ov_choice *c, int n, const char *value)
{
    for (int i = 0; i < n; i++)
        if (strcmp(c[i].value, value) == 0) return i;
    return -1;
}

void ov_row_value_label(const overlay *o, const ov_row *r, int player, char *out, size_t cap)
{
    const char *v = ov_row_value(o, r, player, 0);
    if (r->type == OVR_SLIDER) {
        snprintf(out, cap, "%g%s", atof(v), r->unit);
        return;
    }
    if (r->type == OVR_TEXT) {
        scopy(out, cap, v);
        return;
    }
    if (strcmp(r->source, "prompt_families") == 0 && player > 0 && !o->def->per_player_prompts) {
        scopy(out, cap, "Same as Player 1");
        return;
    }
    {
        ov_choice c[OV_MAX_LIST];
        int n = ov_row_choices(o, r, player, c, OV_MAX_LIST), i = choice_index(c, n, v);
        scopy(out, cap, i >= 0 ? c[i].label : v);
    }
}

/* ---- prompts ------------------------------------------------------------------------------ */

static int forced_family(const overlay *o, int player)
{
    const ov_row *r = prompts_row(o);
    int f;
    if (!r) return -1;
    f = uip_family_from_id(ov_row_value(o, r, o->def->per_player_prompts ? player : 0, 0));
    return f > UIP_FAMILY_KEYBOARD ? f : -1;
}

int ov_binding_family(const overlay *o, int player)
{
    int f = forced_family(o, player);
    if (f > 0) return f;
    if (o->host.device_family && (f = o->host.device_family(o->host.user, player)) > 0) return f;
    if (player == 0 && o->pad_family > 0) return o->pad_family;
    return UIP_FAMILY_XBOX;   /* the unknown pad's prompts */
}

void overlay_input_device(overlay *o, bool keyboard, int pad_family)
{
    int f = UIP_FAMILY_KEYBOARD;
    if (!keyboard) {
        if (pad_family > UIP_FAMILY_KEYBOARD && pad_family < UIP_FAMILIES) o->pad_family = pad_family;
        f = forced_family(o, 0);
        if (f < 0) f = o->pad_family;
    }
    if (f != o->family) {
        o->family = f;
        o->dirty = true;
    }
}

/* ---- the visible rows --------------------------------------------------------------------- */

const ov_row *ov_vis_row(const overlay *o, int i)
{
    if (i < 0 || i >= o->nvis || o->vis[i].kind != 0) return NULL;
    return &o->def->rows[o->vis[i].row];
}

bool ov_vis_disabled(const overlay *o, int i)
{
    const ov_row *r = ov_vis_row(o, i);
    return r && strcmp(r->source, "prompt_families") == 0 && r->per_player && o->player > 0 &&
           !o->def->per_player_prompts;
}

bool ov_vis_focusable(const overlay *o, int i)
{
    const ov_row *r;
    if (i < 0 || i >= o->nvis) return false;
    if (o->vis[i].kind == 1) return true;
    r = ov_vis_row(o, i);
    return r->type != OVR_INFO && r->type != OVR_SEPARATOR && !ov_vis_disabled(o, i);
}

static bool action_handled(const overlay *o, const char *action)
{
    if (strcmp(action, "resume") == 0) return true;   /* the overlay's own */
    return !o->host.has_action || o->host.has_action(o->host.user, action);
}

bool ov_tab_shown(const overlay *o, int tab)
{
    return o->def->tab_count[tab] > 0;
}

bool ov_strip_shown(const overlay *o)
{
    return o->tab == OV_TAB_CONTROLS && o->def->max_players > 1;
}

static int next_focusable(const overlay *o, int from, int dir)
{
    for (int i = from + dir; i >= 0 && i < o->nvis; i += dir)
        if (ov_vis_focusable(o, i)) return i;
    return -1;
}

/* keep: stay on the same row as before (a value changed); otherwise the tab's remembered row. */
static void rebuild_vis(overlay *o, bool keep)
{
    ov_vis was = {-1, -1};
    const ov_def *d = o->def;
    if (keep && o->focus >= 0 && o->focus < o->nvis) was = o->vis[o->focus];
    o->nvis = 0;
    for (int i = 0; i < d->tab_count[o->tab] && o->nvis < OV_MAX_VISIBLE; i++) {
        int idx = d->tab_first[o->tab] + i;
        const ov_row *r = &d->rows[idx];
        if (r->vis_key[0] && strcmp(overlay_value(o, r->vis_key), r->vis_value) != 0) continue;
        if (r->type == OVR_ACTION && !action_handled(o, r->action)) continue;
        o->vis[o->nvis].row = idx;
        o->vis[o->nvis].kind = 0;
        o->nvis++;
    }
    if (o->tab == OV_TAB_CONTROLS && o->player > 0 && o->nvis < OV_MAX_VISIBLE) {
        o->vis[o->nvis].row = -1;
        o->vis[o->nvis].kind = 1;   /* "Remove player" */
        o->nvis++;
    }
    if (was.kind >= 0) {
        for (int i = 0; i < o->nvis; i++)
            if (o->vis[i].row == was.row && o->vis[i].kind == was.kind) { o->focus = i; return; }
    } else {
        o->focus = o->last_focus[o->tab];
    }
    if (o->focus >= o->nvis) o->focus = o->nvis - 1;
    if (o->focus < 0) o->focus = 0;
    if (!ov_vis_focusable(o, o->focus)) {
        int f = next_focusable(o, o->focus, 1);
        if (f < 0) f = next_focusable(o, o->focus, -1);
        o->focus = f < 0 ? 0 : f;
    }
}

/* ---- dialogs ------------------------------------------------------------------------------ */

static void dialog(overlay *o, int kind, const char *title, const char *body, const char *button, bool danger)
{
    o->dlg = kind;
    o->dlg_focus = 0;   /* Cancel: a stray Enter never confirms */
    o->dlg_vis = o->focus;
    o->dlg_danger = danger;
    scopy(o->dlg_title, sizeof o->dlg_title, title);
    scopy(o->dlg_body, sizeof o->dlg_body, body);
    scopy(o->dlg_button, sizeof o->dlg_button, button);
    o->dirty = true;
}

static bool tab_resettable(const overlay *o, int tab)
{
    for (int i = 0; i < o->def->tab_count[tab]; i++) {
        int t = ov_def_row(o->def, tab, i)->type;
        if (t == OVR_TOGGLE || t == OVR_SEGMENTED || t == OVR_DROPDOWN || t == OVR_SLIDER || t == OVR_BINDING || t == OVR_TEXT)
            return true;
    }
    return false;
}

bool ov_tab_resettable(const overlay *o) { return tab_resettable(o, o->tab); }

static void ask_reset(overlay *o)
{
    char body[200];
    if (!tab_resettable(o, o->tab)) return;
    if (o->tab == OV_TAB_CONTROLS && o->def->max_players > 1)
        snprintf(body, sizeof body, "Every setting of Player %d on the Controls tab goes back to its default.", o->player + 1);
    else
        snprintf(body, sizeof body, "Every setting on the %s tab goes back to its default.", ov_tab_names[o->tab]);
    dialog(o, OVD_RESET, "Reset to defaults?", body, "Reset", false);
}

static void reset_tab(overlay *o)
{
    for (int i = 0; i < o->def->tab_count[o->tab]; i++) {
        const ov_row *r = ov_def_row(o->def, o->tab, i);
        int p = r->per_player ? o->player : 0;
        switch (r->type) {
        case OVR_TOGGLE: case OVR_SEGMENTED: case OVR_DROPDOWN: case OVR_SLIDER: case OVR_TEXT:
            set_value(o, r, p, 0, r->def);
            break;
        case OVR_BINDING:
            set_value(o, r, p, 0, row_default(r, p, 0));
            set_value(o, r, p, 1, row_default(r, p, 1));
            break;
        default:
            break;
        }
    }
}

void overlay_close(overlay *o)
{
    if (o->focus >= 0) o->last_focus[o->tab] = o->focus;
    o->open = false;
    o->npending = 0;   /* closing without Apply discards */
    o->dd_open = false;
    o->dlg = OVD_NONE;
    o->rebind = false;
    o->editing = false;
    o->drag_vis = -1;
    o->zone = 0;
    o->dirty = true;
}

void overlay_request_close(overlay *o)
{
    if (o->npending > 0)
        dialog(o, OVD_DISCARD, "Discard changes?", "Some changes haven't been applied. Close the settings and lose them?",
               "Discard", true);
    else
        overlay_close(o);
}

static void run_action(overlay *o, const ov_row *r)
{
    if (strcmp(r->action, "resume") == 0) {
        overlay_request_close(o);
        return;
    }
    if (o->host.action) o->host.action(o->host.user, r->action, o->player);
    o->dirty = true;
}

/* ---- players ------------------------------------------------------------------------------ */

static void switch_player(overlay *o, int p)
{
    if (p < 0 || p >= o->players) return;
    o->player = p;
    o->strip_focus = p;
    rebuild_vis(o, true);
    o->dirty = true;
}

static void commit_players(overlay *o)
{
    char v[12];   /* any int */
    snprintf(v, sizeof v, "%d", o->players);
    commit(o, "players", v);
}

static void add_player(overlay *o)
{
    if (o->players >= o->def->max_players) return;
    o->players++;
    commit_players(o);
    switch_player(o, o->players - 1);
}

/* Players after the removed one move down a place: p3_ becomes p2_ and so on. */
static void remove_player(overlay *o, int p)
{
    config *c = o->cfg;
    if (p <= 0 || p >= o->players) return;
    for (int i = o->npending - 1; i >= 0; i--) {
        int n = 0;
        if (sscanf(o->pending[i].key, "p%d_", &n) == 1 && n > p) drop_pending(o, i);
    }
    for (int n = p + 1; n <= o->players; n++) {
        char pre[16];
        int len = snprintf(pre, sizeof pre, "p%d_", n);
        for (int i = 0; i < c->count;) {
            char key[CONFIG_KEY_MAX], *val;
            if (strncmp(c->e[i].key, pre, (size_t)len) != 0) { i++; continue; }
            scopy(key, sizeof key, c->e[i].key);
            val = malloc(strlen(c->e[i].val) + 1);
            if (!val) return;
            strcpy(val, c->e[i].val);
            config_unset(c, key);   /* the entry at i is gone: don't advance */
            if (n > p + 1) {
                char moved[CONFIG_KEY_MAX + 8];
                snprintf(moved, sizeof moved, "p%d_%s", n - 1, key + len);
                config_set(c, moved, val);
            }
            free(val);
            /* config_set appends: later entries keep their order, so rescanning from i is right */
        }
    }
    o->players--;
    commit_players(o);
    switch_player(o, p < o->players ? p : o->players - 1);
}

/* Choosing a device another player has swaps the two. Player 1 is never left without input
   ("none" becomes "auto"), and "auto" is player 1's alone (another player gets "none"). */
static void set_choice(overlay *o, const ov_row *r, int player, const char *value)
{
    if (r->per_player && strcmp(r->source, "input_devices") == 0 && strcmp(value, "none") != 0 &&
        strcmp(value, "auto") != 0) {
        char old[96];
        scopy(old, sizeof old, ov_row_value(o, r, player, 0));
        for (int q = 0; q < o->players; q++) {
            const char *give = old;
            if (q == player || strcmp(ov_row_value(o, r, q, 0), value) != 0) continue;
            if (q == 0 && strcmp(old, "none") == 0) give = "auto";
            if (q > 0 && strcmp(old, "auto") == 0) give = "none";
            set_value(o, r, q, 0, give);
        }
    }
    set_value(o, r, player, 0, value);
}

/* ---- rebinding ---------------------------------------------------------------------------- */

static void start_rebind(overlay *o, int vis, int col)
{
    o->rebind = true;
    o->rb_vis = vis;
    o->rb_col = col;
    o->rb_step = 0;
    o->rb_start = o->now;
    o->focus = vis;
    o->col = col;
    o->dirty = true;
}

int overlay_capturing(const overlay *o)
{
    if (!o->open || !o->rebind) return 0;
    return o->rb_col == 0 ? 1 : 2;
}

/* "stick_l_up" and "stick_l" overlap, as do "W" and "W,S,A,D". */
static bool token_overlap(const char *a, size_t na, const char *b, size_t nb)
{
    size_t n = na < nb ? na : nb;
    if (na == 0 || nb == 0 || strncmp(a, b, n) != 0) return false;
    if (na == nb) return true;
    return (na > nb ? a[nb] : b[na]) == '_';
}

static bool values_overlap(const char *a, const char *b)
{
    for (const char *pa = a; *pa;) {
        size_t na = strcspn(pa, ",");
        for (const char *pb = b; *pb;) {
            size_t nb = strcspn(pb, ",");
            if (token_overlap(pa, na, pb, nb)) return true;
            pb += nb + (pb[nb] == ',');
        }
        pa += na + (pa[na] == ',');
    }
    return false;
}

static void bind(overlay *o, const ov_row *r, const char *value)
{
    const ov_def *d = o->def;
    for (int i = 0; i < d->nrows; i++) {
        const ov_row *other = &d->rows[i];
        char body[320], label[96];
        if (other == r || other->type != OVR_BINDING) continue;
        if (!values_overlap(ov_row_value(o, other, o->player, o->rb_col), value)) continue;
        o->conflict_row = i;
        o->conflict_col = o->rb_col;
        scopy(label, sizeof label, other->label);
        snprintf(body, sizeof body, "This input is already used for \"%s\". Use it here instead? \"%s\" will be left unbound.",
                 label, label);
        dialog(o, OVD_CONFLICT, "Already in use", body, "Use here", false);
        o->dlg_vis = o->rb_vis;
        scopy(o->dlg_value, sizeof o->dlg_value, value);
        return;
    }
    set_value(o, r, o->player, o->rb_col, value);
}

void overlay_capture(overlay *o, const char *name)
{
    const ov_row *r = ov_vis_row(o, o->rb_vis);
    char value[96] = "";
    if (!o->rebind || !r || !name || !name[0]) return;
    if (o->rb_col == 0 && r->stick) {
        for (int i = 0; i < o->rb_step; i++)
            if (strcmp(o->rb_keys[i], name) == 0) return;   /* one key per direction */
        scopy(o->rb_keys[o->rb_step], sizeof o->rb_keys[0], name);
        if (++o->rb_step < 4) {
            o->rb_start = o->now;   /* each direction gets its own countdown */
            o->dirty = true;
            return;
        }
        for (int i = 0; i < 4; i++) {
            if (i) scat(value, sizeof value, ",");
            scat(value, sizeof value, o->rb_keys[i]);
        }
    } else if (o->rb_col == 1 && r->stick) {
        if (strncmp(name, "stick_l", 7) == 0) scopy(value, sizeof value, "stick_l");
        else if (strncmp(name, "stick_r", 7) == 0) scopy(value, sizeof value, "stick_r");
        else if (strncmp(name, "dpad", 4) == 0) scopy(value, sizeof value, "dpad");
        else return;   /* a stick row takes a stick or the D-pad */
    } else {
        scopy(value, sizeof value, name);
    }
    o->rebind = false;
    o->dirty = true;
    bind(o, r, value);
}

/* ---- text rows ---------------------------------------------------------------------------- */

static void start_edit(overlay *o, int vis)
{
    const ov_row *r = ov_vis_row(o, vis);
    if (!r) return;
    o->editing = true;
    o->ed_vis = vis;
    o->focus = vis;
    scopy(o->ed_buf, sizeof o->ed_buf, ov_row_value(o, r, r->per_player ? o->player : 0, 0));
    o->dirty = true;
}

/* keep: the typed text becomes the value (an empty one is the default again); else it is dropped */
static void end_edit(overlay *o, bool keep)
{
    const ov_row *r = ov_vis_row(o, o->ed_vis);
    o->editing = false;
    o->dirty = true;
    if (keep && r) set_value(o, r, r->per_player ? o->player : 0, 0, o->ed_buf[0] ? o->ed_buf : r->def);
}

bool overlay_editing(const overlay *o) { return o->open && o->editing; }

void overlay_text(overlay *o, const char *s)
{
    const ov_row *r = ov_vis_row(o, o->ed_vis);
    size_t n = strlen(o->ed_buf), max;
    if (!overlay_editing(o) || !r || !s) return;
    max = (size_t)r->max < sizeof o->ed_buf - 1 ? (size_t)r->max : sizeof o->ed_buf - 1;
    while (*s) {
        /* whole UTF-8 characters only, so a full field never ends in half of one */
        size_t len = ((unsigned char)*s & 0x80) == 0 ? 1 : ((unsigned char)*s & 0xE0) == 0xC0 ? 2
                   : ((unsigned char)*s & 0xF0) == 0xE0 ? 3 : 4;
        size_t have = 1;
        while (have < len && s[have]) have++;
        bool ok = have == len && (unsigned char)*s >= 32 && *s != 127;
        if (r->ascii && ((unsigned char)*s >= 127)) ok = false;
        if (ok && n + len > max) break;
        if (ok) {
            memcpy(o->ed_buf + n, s, len);
            n += len;
            o->ed_buf[n] = 0;
        }
        s += have;
    }
    o->dirty = true;
}

void overlay_text_backspace(overlay *o)
{
    size_t n = strlen(o->ed_buf);
    if (!overlay_editing(o) || !n) return;
    do n--;
    while (n > 0 && ((unsigned char)o->ed_buf[n] & 0xC0) == 0x80);   /* the whole last character */
    o->ed_buf[n] = 0;
    o->dirty = true;
}

/* ---- navigation --------------------------------------------------------------------------- */

static void change_tab(overlay *o, int tab)
{
    if (tab == o->tab || !ov_tab_shown(o, tab)) return;
    if (o->focus >= 0) o->last_focus[o->tab] = o->focus;
    o->tab = tab;
    o->zone = 0;
    o->col = 0;
    o->dd_open = false;
    rebuild_vis(o, false);
    o->follow = true;
    o->dirty = true;
}

static void step_tab(overlay *o, int dir)
{
    for (int k = 1; k <= OV_TABS; k++) {
        int t = ((o->tab + dir * k) % OV_TABS + OV_TABS) % OV_TABS;
        if (ov_tab_shown(o, t)) { change_tab(o, t); return; }
    }
}

static void open_dropdown(overlay *o, int vis)
{
    const ov_row *r = ov_vis_row(o, vis);
    if (!r) return;
    o->dd_count = ov_row_choices(o, r, r->per_player ? o->player : 0, o->dd_items, OV_MAX_LIST);
    if (o->dd_count <= 0) return;
    o->dd_open = true;
    o->dd_vis = vis;
    o->dd_sel = choice_index(o->dd_items, o->dd_count, ov_row_value(o, r, r->per_player ? o->player : 0, 0));
    if (o->dd_sel < 0) o->dd_sel = 0;
    o->dd_scroll = -1;   /* the draw puts the selection in view */
    o->dirty = true;
}

static void slider_set(overlay *o, const ov_row *r, float v)
{
    char s[32];
    if (v < r->min) v = r->min;
    if (v > r->max) v = r->max;
    v = r->min + roundf((v - r->min) / r->step) * r->step;
    snprintf(s, sizeof s, "%g", v);
    set_value(o, r, 0, 0, s);
}

/* Left/Right on a row: the previous or next value (no wrapping), or the other binding column. */
static void change(overlay *o, int dir)
{
    const ov_row *r = ov_vis_row(o, o->focus);
    int p;
    if (!r || ov_vis_disabled(o, o->focus)) return;
    p = r->per_player ? o->player : 0;
    switch (r->type) {
    case OVR_TOGGLE:
        set_value(o, r, p, 0, r->choices[dir > 0 ? 1 : 0].value);
        break;
    case OVR_SEGMENTED:
    case OVR_DROPDOWN: {
        ov_choice c[OV_MAX_LIST];
        int n = ov_row_choices(o, r, p, c, OV_MAX_LIST), i = choice_index(c, n, ov_row_value(o, r, p, 0)) + dir;
        if (n > 0 && i >= 0 && i < n) set_choice(o, r, p, c[i].value);
        break;
    }
    case OVR_SLIDER:
        slider_set(o, r, (float)atof(ov_row_value(o, r, 0, 0)) + (float)dir * r->step);
        break;
    case OVR_BINDING:
        if (o->col != (dir > 0)) { o->col = dir > 0; o->dirty = true; }
        break;
    default:
        break;
    }
}

static void activate(overlay *o, int vis)
{
    const ov_row *r = ov_vis_row(o, vis);
    char title[96], body[200];
    if (vis >= 0 && vis < o->nvis && o->vis[vis].kind == 1) {
        snprintf(title, sizeof title, "Remove Player %d?", o->player + 1);
        snprintf(body, sizeof body, "Player %d's device and controls are removed. Players after them move up a place.",
                 o->player + 1);
        dialog(o, OVD_REMOVE_PLAYER, title, body, "Remove player", true);
        return;
    }
    if (!r || ov_vis_disabled(o, vis)) return;
    switch (r->type) {
    case OVR_TOGGLE: {
        int p = r->per_player ? o->player : 0;
        set_value(o, r, p, 0, r->choices[strcmp(ov_row_value(o, r, p, 0), r->choices[1].value) == 0 ? 0 : 1].value);
        break;
    }
    case OVR_SEGMENTED: {
        ov_choice c[OV_MAX_LIST];
        int p = r->per_player ? o->player : 0;
        int n = ov_row_choices(o, r, p, c, OV_MAX_LIST), i = choice_index(c, n, ov_row_value(o, r, p, 0));
        if (n > 0) set_choice(o, r, p, c[(i + 1) % n].value);
        break;
    }
    case OVR_DROPDOWN:
        open_dropdown(o, vis);
        break;
    case OVR_BINDING:
        start_rebind(o, vis, o->col);
        break;
    case OVR_TEXT:
        start_edit(o, vis);
        break;
    case OVR_ACTION:
        if (r->confirm)
            dialog(o, OVD_ACTION, r->confirm_title, r->confirm_body, r->confirm_button[0] ? r->confirm_button : r->button,
                   r->style == OVS_DANGER || r->danger);
        else
            run_action(o, r);
        break;
    default:
        break;
    }
}

static void dialog_answer(overlay *o, bool confirmed)
{
    int kind = o->dlg;
    o->dlg = OVD_NONE;
    o->dirty = true;
    if (!confirmed) return;
    switch (kind) {
    case OVD_ACTION: {
        const ov_row *r = ov_vis_row(o, o->dlg_vis);
        if (r) run_action(o, r);
        break;
    }
    case OVD_RESET:
        reset_tab(o);
        break;
    case OVD_DISCARD:
        overlay_close(o);
        break;
    case OVD_CONFLICT: {
        const ov_row *r = ov_vis_row(o, o->dlg_vis);
        set_value(o, &o->def->rows[o->conflict_row], o->player, o->conflict_col, "");
        if (r) set_value(o, r, o->player, o->conflict_col, o->dlg_value);
        break;
    }
    case OVD_REMOVE_PLAYER:
        remove_player(o, o->player);
        break;
    default:
        break;
    }
}

void overlay_nav(overlay *o, int nav)
{
    if (!o->open || o->rebind) return;   /* a waiting binding ends by its countdown only */
    o->dirty = true;
    /* after a click the ring is hidden: the first arrow only shows where the focus is */
    if (!o->ring) {
        o->ring = true;
        if (!o->editing && !o->dd_open && (nav == OVN_LEFT || nav == OVN_RIGHT || nav == OVN_UP || nav == OVN_DOWN))
            return;
    }
    if (o->editing) {
        if (nav == OVN_OK || nav == OVN_BACK) end_edit(o, nav == OVN_OK);
        return;
    }
    if (o->dlg) {
        if (nav == OVN_LEFT || nav == OVN_UP) o->dlg_focus = 0;
        else if (nav == OVN_RIGHT || nav == OVN_DOWN) o->dlg_focus = 1;
        else if (nav == OVN_OK) dialog_answer(o, o->dlg_focus == 1);
        else if (nav == OVN_BACK) dialog_answer(o, false);
        return;
    }
    if (o->dd_open) {
        const ov_row *r = ov_vis_row(o, o->dd_vis);
        if (nav == OVN_UP && o->dd_sel > 0) o->dd_sel--;
        else if (nav == OVN_DOWN && o->dd_sel < o->dd_count - 1) o->dd_sel++;
        else if (nav == OVN_OK) {
            o->dd_open = false;
            if (r) set_choice(o, r, r->per_player ? o->player : 0, o->dd_items[o->dd_sel].value);
        } else if (nav == OVN_BACK) o->dd_open = false;
        return;
    }
    switch (nav) {
    case OVN_TAB_PREV: step_tab(o, -1); return;
    case OVN_TAB_NEXT: step_tab(o, 1); return;
    case OVN_BACK: overlay_request_close(o); return;
    case OVN_APPLY: if (o->npending) apply_pending(o); return;
    case OVN_RESET: ask_reset(o); return;
    default: break;
    }
    if (o->zone == 1) {
        int last = o->players < o->def->max_players ? o->players : o->players - 1;
        if (nav == OVN_LEFT && o->strip_focus > 0) o->strip_focus--;
        else if (nav == OVN_RIGHT && o->strip_focus < last) o->strip_focus++;
        else if (nav == OVN_DOWN) { o->zone = 0; o->follow = true; return; }
        else if (nav == OVN_OK && o->strip_focus == o->players) { add_player(o); return; }
        if (o->strip_focus < o->players && o->strip_focus != o->player) switch_player(o, o->strip_focus);
        return;
    }
    switch (nav) {
    case OVN_UP: {
        int f = next_focusable(o, o->focus, -1);
        if (f >= 0) o->focus = f;
        else if (ov_strip_shown(o)) { o->zone = 1; o->strip_focus = o->player; }
        o->follow = true;
        break;
    }
    case OVN_DOWN: {
        int f = next_focusable(o, o->focus, 1);
        if (f >= 0) o->focus = f;
        o->follow = true;
        break;
    }
    case OVN_LEFT: change(o, -1); break;
    case OVN_RIGHT: change(o, 1); break;
    case OVN_OK: activate(o, o->focus); break;
    default: break;
    }
    if (o->focus >= 0 && o->focus < o->nvis && ov_vis_row(o, o->focus) &&
        ov_vis_row(o, o->focus)->type != OVR_BINDING)
        o->col = 0;
}

/* ---- mouse -------------------------------------------------------------------------------- */

void ov_add_hit(overlay *o, int kind, int a, int b, float x, float y, float w, float h)
{
    ov_hit *t;
    if (o->nhits >= OV_MAX_HITS) return;
    t = &o->hits[o->nhits++];
    t->x = x; t->y = y; t->w = w; t->h = h;
    t->kind = kind; t->a = a; t->b = b;
}

static const ov_hit *hit_at(const overlay *o, float x, float y)
{
    for (int i = o->nhits - 1; i >= 0; i--) {
        const ov_hit *t = &o->hits[i];
        if (x >= t->x && y >= t->y && x < t->x + t->w && y < t->y + t->h) return t;
    }
    return NULL;
}

static void drag_slider(overlay *o, float x)
{
    const ov_row *r = ov_vis_row(o, o->drag_vis);
    float t;
    if (!r || o->drag_w <= 0) return;
    t = (x - o->drag_x) / o->drag_w;
    if (t < 0) t = 0;
    if (t > 1) t = 1;
    slider_set(o, r, r->min + t * (r->max - r->min));
}

void overlay_mouse_move(overlay *o, float x, float y)
{
    const ov_hit *t;
    o->mx = x;
    o->my = y;
    if (!o->open) return;
    if (o->drag_vis >= 0) { drag_slider(o, x); return; }
    if (o->rebind || o->editing) return;
    t = hit_at(o, x, y);
    /* what's under the mouse gets a brighter background; the focus (the ring) moves only with a
       click or a key (the user, 2026-12-06) */
    {
        int kind = t ? t->kind : -1, a = t ? t->a : 0;
        if (kind != o->hover_kind || a != o->hover_a) {
            o->hover_kind = kind;
            o->hover_a = a;
            o->dirty = true;
        }
    }
    /* an open list's highlight is its own hover */
    if (t && o->dd_open && !o->dlg && t->kind == HIT_DD_ITEM && t->a != o->dd_sel) {
        o->dd_sel = t->a;
        o->dirty = true;
    }
}

static bool row_hit(int kind)
{
    switch (kind) {
    case HIT_ROW: case HIT_SEGMENT: case HIT_DROPDOWN: case HIT_SLIDER: case HIT_TOGGLE: case HIT_BIND:
    case HIT_BUTTON: case HIT_TEXT:
        return true;
    default:
        return false;
    }
}

bool ov_hovered(const overlay *o, int kind, int a)
{
    if (o->rebind || o->editing || o->drag_vis >= 0) return false;
    if (o->hover_a != a) return false;
    if (kind == HIT_ROW ? !row_hit(o->hover_kind) : o->hover_kind != kind) return false;
    if (o->dlg) return kind == HIT_DIALOG_BUTTON;   /* under the dialog, only its buttons */
    return !o->dd_open || kind == HIT_DD_ITEM;
}

void overlay_mouse_button(overlay *o, float x, float y, bool down)
{
    const ov_hit *t;
    o->mx = x;
    o->my = y;
    o->mdown = down;
    if (!o->open) return;
    if (!down) {
        if (o->drag_vis >= 0) { o->drag_vis = -1; o->dirty = true; }
        return;
    }
    if (o->rebind) return;
    t = hit_at(o, x, y);
    o->dirty = true;
    o->ring = false;   /* a click hides the focus ring until a key or a pad */
    if (o->editing) {
        end_edit(o, true);   /* a click elsewhere keeps what was typed */
        if (t && t->kind == HIT_TEXT && t->a == o->ed_vis) return;
    }
    if (o->dlg) {
        if (t && t->kind == HIT_DIALOG_BUTTON) dialog_answer(o, t->a == 1);
        return;
    }
    if (o->dd_open) {
        const ov_row *r = ov_vis_row(o, o->dd_vis);
        if (t && t->kind == HIT_DD_ITEM) {
            o->dd_open = false;
            if (r) set_choice(o, r, r->per_player ? o->player : 0, o->dd_items[t->a].value);
        } else if (!t || t->kind != HIT_DD_LIST) {
            o->dd_open = false;   /* a click elsewhere closes the list */
        }
        return;
    }
    if (!t) return;
    switch (t->kind) {
    case HIT_TAB: change_tab(o, t->a); break;
    case HIT_TAB_PREV: step_tab(o, -1); break;
    case HIT_TAB_NEXT: step_tab(o, 1); break;
    case HIT_CLOSE: overlay_request_close(o); break;
    case HIT_CHIP: o->zone = 0; switch_player(o, t->a); break;
    case HIT_ADD_PLAYER: add_player(o); break;
    case HIT_RESET: ask_reset(o); break;
    case HIT_APPLY: if (o->npending) apply_pending(o); break;
    case HIT_ROW:
        if (ov_vis_focusable(o, t->a)) { o->focus = t->a; o->zone = 0; }
        break;
    case HIT_SEGMENT: {
        const ov_row *r = ov_vis_row(o, t->a);
        ov_choice c[OV_MAX_LIST];
        int p, n;
        if (!r || ov_vis_disabled(o, t->a)) break;
        p = r->per_player ? o->player : 0;
        n = ov_row_choices(o, r, p, c, OV_MAX_LIST);
        o->focus = t->a;
        if (t->b < n) set_choice(o, r, p, c[t->b].value);
        break;
    }
    case HIT_DROPDOWN:
        o->focus = t->a;
        if (!ov_vis_disabled(o, t->a)) open_dropdown(o, t->a);
        break;
    case HIT_TOGGLE:
    case HIT_BUTTON:
    case HIT_TEXT:
        o->focus = t->a;
        activate(o, t->a);
        break;
    case HIT_SLIDER:
        o->focus = t->a;
        o->drag_vis = t->a;
        o->drag_x = t->x;
        o->drag_w = t->w;
        drag_slider(o, x);
        break;
    case HIT_BIND:
        o->focus = t->a;
        o->col = t->b;
        start_rebind(o, t->a, t->b);   /* this click is not the binding: capture starts with the next input */
        break;
    default:
        break;
    }
}

void overlay_mouse_wheel(overlay *o, float dy)
{
    if (!o->open || o->dlg || o->rebind || o->editing) return;
    if (o->dd_open) {
        /* the wheel moves the choice; the list follows it */
        if (dy > 0 && o->dd_sel > 0) o->dd_sel--;
        else if (dy < 0 && o->dd_sel < o->dd_count - 1) o->dd_sel++;
    } else {
        o->scroll[o->tab] -= dy * 60;
    }
    o->follow = false;
    o->dirty = true;
}

/* ---- life ---------------------------------------------------------------------------------- */

void overlay_init(overlay *o, const ov_def *def, const ov_host *host, config *cfg)
{
    memset(o, 0, sizeof *o);
    o->def = def;
    o->hover_kind = -1;
    o->ring = true;   /* opened with F1 or L3+R3 */
    if (host) o->host = *host;
    o->cfg = cfg;
    o->players = atoi(config_get(cfg, "players", "1"));
    if (o->players < 1) o->players = 1;
    if (o->players > def->max_players) o->players = def->max_players;
    o->family = UIP_FAMILY_KEYBOARD;
    o->pad_family = UIP_FAMILY_XBOX;
    o->drag_vis = -1;
    o->scale = 1;
    o->tab = OV_TAB_VIDEO;
    while (o->tab < OV_TABS - 1 && !ov_tab_shown(o, o->tab)) o->tab++;
}

void overlay_free(overlay *o)
{
    free(o->pending);
    o->pending = NULL;
    o->npending = o->cap_pending = 0;
}

void overlay_open(overlay *o)
{
    if (o->open) return;
    o->open = true;
    o->zone = 0;
    o->strip_focus = o->player;
    if (o->player >= o->players) o->player = o->players - 1;
    rebuild_vis(o, false);
    o->follow = true;
    o->dirty = true;
}

void overlay_tick(overlay *o, uint64_t now_ms)
{
    o->now = now_ms;
    if (o->open && o->rebind) {
        o->dirty = true;   /* the cell drains */
        if (now_ms - o->rb_start >= OV_REBIND_MS) o->rebind = false;
    }
}

void overlay_goto(overlay *o, int tab, int player, const char *row_id)
{
    if (!o->open) overlay_open(o);
    if (tab >= 0 && tab < OV_TABS) change_tab(o, tab);
    if (player >= 0 && player < o->players) switch_player(o, player);
    o->zone = 0;
    if (row_id && (strcmp(row_id, "player_chips") == 0 || strcmp(row_id, "add_player") == 0)) {
        if (ov_strip_shown(o)) {
            o->zone = 1;
            o->strip_focus = row_id[0] == 'a' && o->players < o->def->max_players ? o->players : o->player;
        }
    } else if (row_id) {
        for (int i = 0; i < o->nvis; i++) {
            const ov_row *r = ov_vis_row(o, i);
            if (r && strcmp(r->id, row_id) == 0 && ov_vis_focusable(o, i)) { o->focus = i; break; }
        }
    }
    o->follow = true;
    o->dirty = true;
}

/* ---- key labels --------------------------------------------------------------------------- */

static const char *const key_names[][2] = {
    {"Return", "Enter"}, {"Left Shift", "Shift"}, {"Right Shift", "R Shift"}, {"Left Ctrl", "Ctrl"},
    {"Right Ctrl", "R Ctrl"}, {"Left Alt", "Alt"}, {"Right Alt", "AltGr"}, {"Up", "\xE2\x86\x91"},
    {"Down", "\xE2\x86\x93"}, {"Left", "\xE2\x86\x90"}, {"Right", "\xE2\x86\x92"}, {"Escape", "Esc"},
    {"Backspace", "Bksp"}, {"Keypad Enter", "Num Enter"}, {"Left GUI", "Win"}, {"Right GUI", "R Win"},
    {"Mouse Left", "LMB"}, {"Mouse Right", "RMB"}, {"Mouse Middle", "MMB"}, {"Mouse X1", "Mouse 4"},
    {"Mouse X2", "Mouse 5"},
};

static void one_label(const char *name, size_t n, char *out, size_t cap)
{
    char k[64];
    snprintf(k, sizeof k, "%.*s", (int)(n < 63 ? n : 63), name);
    for (size_t i = 0; i < sizeof key_names / sizeof key_names[0]; i++)
        if (strcmp(k, key_names[i][0]) == 0) { scopy(out, cap, key_names[i][1]); return; }
    scopy(out, cap, k);
}

/* One character (a letter, or an arrow's three UTF-8 bytes)? */
static bool single_char(const char *s)
{
    size_t n = strlen(s);
    return n == 1 || (n >= 2 && n <= 4 && ((unsigned char)s[0] & 0xC0) == 0xC0 && strlen(s) == n &&
                      (n == 2 ? ((unsigned char)s[0] & 0xE0) == 0xC0 : n == 3 ? ((unsigned char)s[0] & 0xF0) == 0xE0
                                                                              : ((unsigned char)s[0] & 0xF8) == 0xF0));
}

void overlay_key_label(const char *value, char *out, size_t cap)
{
    char parts[4][32];
    int n = 0;
    bool singles = true;
    out[0] = 0;
    if (!value || !value[0]) { scopy(out, cap, "\xE2\x80\x94"); return; }   /* unbound: an em dash */
    for (const char *p = value; *p && n < 4;) {
        size_t len = strcspn(p, ",");
        one_label(p, len, parts[n], sizeof parts[n]);
        singles = singles && single_char(parts[n]);
        n++;
        p += len + (p[len] == ',');
    }
    for (int i = 0; i < n; i++) {
        /* a stick is stored up, down, left, right; it reads up, left, down, right (WASD) */
        int k = n == 4 ? (int[]){0, 2, 1, 3}[i] : i;
        if (i && !singles) scat(out, cap, " ");
        scat(out, cap, parts[k]);
    }
}
