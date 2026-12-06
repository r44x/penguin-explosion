#include "ui/overlay_def.h"

#include "core/json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *const ov_tab_names[OV_TABS] = {"Video", "Audio", "Controls", "Game", "Saves", "Recompilation", "System"};
const char *const ov_tab_ids[OV_TABS] = {"video", "audio", "controls", "game", "saves", "recompilation", "system"};

static const char *const type_ids[OVR_TYPES] = {"toggle", "segmented", "dropdown", "slider", "binding", "action",
                                                "info", "separator", "text"};

/* The template's built-in rows. A project's row {"builtin": "<name>", ...} starts from one of these and
   overrides any field. Their keys and defaults are the ones the template's window code reads
   (platform/overlay_host.c); a project that renames a key reads it itself. */
static const char builtins[] =
    "{"
    "\"window_mode\": {\"type\": \"segmented\", \"label\": \"Window mode\", \"ini\": \"video_window\","
    "  \"default\": \"windowed\", \"help\": \"Windowed, or borderless full screen.\","
    "  \"choices\": [{\"label\": \"Windowed\", \"value\": \"windowed\"}, {\"label\": \"Borderless\", \"value\": \"borderless\"}]},"
    "\"resolution\": {\"type\": \"dropdown\", \"label\": \"Resolution\", \"ini\": \"video_resolution\","
    "  \"default\": \"desktop\", \"source\": \"display_modes\", \"launcher\": false,"
    "  \"visible_if\": {\"video_window\": \"windowed\"}},"
    "\"frame_rate\": {\"type\": \"dropdown\", \"label\": \"Frame rate\", \"ini\": \"video_frame_rate\","
    "  \"default\": \"display\", \"source\": \"refresh_rates\", \"launcher\": false},"
    "\"vsync\": {\"type\": \"toggle\", \"label\": \"V-Sync\", \"ini\": \"video_vsync\", \"default\": \"1\","
    "  \"help\": \"Waits for the display before showing each frame, so the picture never tears.\"},"
    "\"master_volume\": {\"type\": \"slider\", \"label\": \"Master volume\", \"ini\": \"audio_volume\","
    "  \"default\": \"100\", \"min\": 0, \"max\": 100, \"step\": 5, \"unit\": \"%\", \"live\": true},"
    "\"input_device\": {\"type\": \"dropdown\", \"label\": \"Input device\", \"ini\": \"device\", \"default\": \"auto\","
    "  \"source\": \"input_devices\", \"live\": true, \"per_player\": true},"
    "\"button_prompts\": {\"type\": \"dropdown\", \"label\": \"Button prompts\", \"ini\": \"prompts\","
    "  \"default\": \"auto\", \"source\": \"prompt_families\", \"live\": true, \"per_player\": true},"
    "\"open_saves\": {\"type\": \"action\", \"label\": \"Open the save folder\", \"sub_source\": \"save_folder\","
    "  \"action\": \"open_saves\", \"button\": \"Open\"},"
    "\"save_stats\": {\"type\": \"info\", \"info\": \"stats\", \"source\": \"save_stats\"},"
    "\"separator\": {\"type\": \"separator\"},"
    "\"export_saves\": {\"type\": \"action\", \"label\": \"Export saves\", \"action\": \"export_saves\", \"button\": \"Export\"},"
    "\"import_saves\": {\"type\": \"action\", \"label\": \"Import saves\", \"action\": \"import_saves\", \"button\": \"Import\","
    "  \"confirm\": {\"title\": \"Import saves?\", \"body\": \"This replaces your current saves. They are copied to a backup folder first.\","
    "  \"button\": \"Import saves\"}},"
    "\"reset_recompilation\": {\"type\": \"action\", \"label\": \"Reset recompilation\","
    "  \"sub\": \"Recompiles the game the next time it launches\", \"action\": \"reset_recompilation\","
    "  \"button\": \"Reset\", \"style\": \"danger\","
    "  \"confirm\": {\"title\": \"Reset recompilation?\", \"body\": \"The game's code will be recompiled the next time it starts. This can take a few minutes.\","
    "  \"button\": \"Reset\"}},"
    "\"about\": {\"type\": \"info\", \"info\": \"about\"},"
    "\"resume\": {\"type\": \"action\", \"label\": \"Resume game\", \"action\": \"resume\", \"button\": \"Resume\", \"style\": \"primary\"},"
    "\"restart\": {\"type\": \"action\", \"label\": \"Restart game\", \"sub\": \"Unsaved progress will be lost\","
    "  \"action\": \"restart\", \"button\": \"Restart\","
    "  \"confirm\": {\"title\": \"Restart the game?\", \"body\": \"The game will start again. Any unsaved progress will be lost.\","
    "  \"button\": \"Restart game\"}},"
    "\"back_to_launcher\": {\"type\": \"action\", \"label\": \"Back to launcher\", \"sub\": \"Unsaved progress will be lost\","
    "  \"action\": \"launcher\", \"button\": \"Launcher\","
    "  \"confirm\": {\"title\": \"Back to the launcher?\", \"body\": \"The game will close and the launcher will open. Any unsaved progress will be lost.\","
    "  \"button\": \"Close the game\"}},"
    "\"quit\": {\"type\": \"action\", \"label\": \"Quit game\", \"sub\": \"Unsaved progress will be lost\", \"danger\": true,"
    "  \"action\": \"quit\", \"button\": \"Quit to desktop\", \"style\": \"danger\","
    "  \"confirm\": {\"title\": \"Quit to desktop?\", \"body\": \"The game will close. Any unsaved progress will be lost.\","
    "  \"button\": \"Quit game\"}}"
    "}";

static void copy(char *dst, size_t cap, const char *src)
{
    if (src == dst) return;   /* a field kept as it was */
    snprintf(dst, cap, "%s", src ? src : "");
}

#define COPY(field, key) copy(field, sizeof field, json_string(o, key, field))

static bool fail(char *err, size_t cap, int line, const char *fmt, const char *what)
{
    char msg[200];
    snprintf(msg, sizeof msg, fmt, what);
    snprintf(err, cap, "line %d: %s", line, msg);
    return false;
}

/* Applies the fields of a row object o over r. */
static bool apply_fields(ov_row *r, const json_value *o, char *err, size_t cap)
{
    const json_value *v;
    const char *t = json_string(o, "type", NULL);
    if (t) {
        int k;
        for (k = 0; k < OVR_TYPES; k++)
            if (strcmp(t, type_ids[k]) == 0) break;
        if (k == OVR_TYPES) return fail(err, cap, o->line, "unknown row type \"%s\"", t);
        r->type = k;
    }
    COPY(r->id, "id");
    COPY(r->label, "label");
    COPY(r->sub, "sub");
    COPY(r->sub_source, "sub_source");
    COPY(r->ini, "ini");
    COPY(r->help, "help");
    COPY(r->source, "source");
    COPY(r->unit, "unit");
    COPY(r->key_def, "key");
    COPY(r->pad_def, "pad");
    COPY(r->action, "action");
    COPY(r->button, "button");
    COPY(r->text, "text");
    v = json_get(o, "default");
    if (v && v->type == JSON_STRING) copy(r->def, sizeof r->def, v->string);
    else if (v && v->type == JSON_NUMBER) snprintf(r->def, sizeof r->def, "%g", v->number);
    else if (v && (v->type == JSON_TRUE || v->type == JSON_FALSE)) copy(r->def, sizeof r->def, v->type == JSON_TRUE ? "1" : "0");
    else if (v) return fail(err, cap, v->line, "%s: a default is a string, a number or true/false", "default");
    r->live = json_bool(o, "live", r->live);
    r->launcher = json_bool(o, "launcher", r->launcher);
    r->advanced = json_bool(o, "advanced", r->advanced);
    r->per_player = json_bool(o, "per_player", r->per_player);
    r->danger = json_bool(o, "danger", r->danger);
    r->stick = json_bool(o, "stick", r->stick);
    r->ascii = json_bool(o, "ascii", r->ascii);
    r->min = (float)json_number(o, "min", r->min);
    r->max = (float)json_number(o, "max", r->max);
    r->step = (float)json_number(o, "step", r->step);
    if ((t = json_string(o, "style", NULL)) != NULL) {
        if (strcmp(t, "normal") == 0) r->style = OVS_NORMAL;
        else if (strcmp(t, "primary") == 0) r->style = OVS_PRIMARY;
        else if (strcmp(t, "danger") == 0) r->style = OVS_DANGER;
        else return fail(err, cap, o->line, "unknown style \"%s\" (normal, primary, danger)", t);
    }
    if ((t = json_string(o, "info", NULL)) != NULL) {
        if (strcmp(t, "text") == 0) r->info = OVI_TEXT;
        else if (strcmp(t, "stats") == 0) r->info = OVI_STATS;
        else if (strcmp(t, "about") == 0) r->info = OVI_ABOUT;
        else return fail(err, cap, o->line, "unknown info kind \"%s\" (text, stats, about)", t);
    }
    if ((v = json_get(o, "confirm")) != NULL) {
        if (v->type == JSON_FALSE) {
            r->confirm = false;
        } else if (v->type == JSON_OBJECT) {
            r->confirm = true;
            copy(r->confirm_title, sizeof r->confirm_title, json_string(v, "title", r->confirm_title));
            copy(r->confirm_body, sizeof r->confirm_body, json_string(v, "body", r->confirm_body));
            copy(r->confirm_button, sizeof r->confirm_button, json_string(v, "button", r->confirm_button));
        } else {
            return fail(err, cap, v->line, "%s is false or an object with title, body and button", "confirm");
        }
    }
    if ((v = json_get(o, "visible_if")) != NULL && v->type == JSON_NULL) {
        r->vis_key[0] = r->vis_value[0] = 0;   /* always shown (a built-in row's rule dropped) */
    } else if (v) {
        if (v->type != JSON_OBJECT || v->count != 1 || v->items[0].type != JSON_STRING)
            return fail(err, cap, v->line, "%s is null or an object with one setting and its value", "visible_if");
        copy(r->vis_key, sizeof r->vis_key, v->keys[0]);
        copy(r->vis_value, sizeof r->vis_value, v->items[0].string);
    }
    if ((v = json_get(o, "choices")) != NULL) {
        if (v->type != JSON_ARRAY || v->count == 0) return fail(err, cap, v->line, "%s is a list of {label, value}", "choices");
        free(r->choices);
        r->choices = calloc(v->count, sizeof *r->choices);
        if (!r->choices) return fail(err, cap, v->line, "%s", "out of memory");
        r->nchoices = (int)v->count;
        for (size_t i = 0; i < v->count; i++) {
            const json_value *c = &v->items[i];
            const json_value *val = json_get(c, "value");
            if (c->type != JSON_OBJECT || !json_string(c, "label", NULL) || !val)
                return fail(err, cap, c->line, "%s: each choice has a label and a value", "choices");
            copy(r->choices[i].label, sizeof r->choices[i].label, json_string(c, "label", ""));
            if (val->type == JSON_STRING) copy(r->choices[i].value, sizeof r->choices[i].value, val->string);
            else if (val->type == JSON_NUMBER) snprintf(r->choices[i].value, sizeof r->choices[i].value, "%g", val->number);
            else return fail(err, cap, val->line, "%s: a value is a string or a number", "choices");
        }
    }
    return true;
}

static bool check_row(const ov_row *r, int line, char *err, size_t cap)
{
    bool value_row = r->type == OVR_TOGGLE || r->type == OVR_SEGMENTED || r->type == OVR_DROPDOWN || r->type == OVR_SLIDER ||
                     r->type == OVR_TEXT;
    if ((value_row || r->type == OVR_BINDING || r->type == OVR_ACTION) && !r->label[0])
        return fail(err, cap, line, "%s row without a label", type_ids[r->type]);
    if (value_row && !r->ini[0]) return fail(err, cap, line, "\"%s\" has no ini key", r->label);
    if ((r->type == OVR_SEGMENTED || (r->type == OVR_DROPDOWN && !r->source[0])) && r->nchoices == 0)
        return fail(err, cap, line, "\"%s\" has no choices", r->label);
    if (r->type == OVR_SLIDER && (r->max <= r->min || r->step <= 0))
        return fail(err, cap, line, "\"%s\": a slider needs min < max and a step", r->label);
    if (r->type == OVR_BINDING && !r->id[0]) return fail(err, cap, line, "binding \"%s\" has no id", r->label);
    if (r->type == OVR_ACTION && !r->action[0]) return fail(err, cap, line, "\"%s\" has no action", r->label);
    return true;
}

/* The launcher section: {"console": "...", "title": "...", "facts": [...], "actions": [...]}, all
   optional. */
static bool load_launcher(ov_def *d, const json_value *o, char *err, size_t cap)
{
    static const char *const facts[] = {"product_code", "format", "version", "region", "native_code"};
    static const char *const def_facts[] = {"product_code", "format", "version", "native_code"};
    const json_value *v;
    for (int i = 0; i < 4; i++) copy(d->lnc_facts[i], sizeof d->lnc_facts[i], def_facts[i]);
    d->lnc_nfacts = 4;
    if (!o) return true;
    if (o->type != JSON_OBJECT) return fail(err, cap, o->line, "%s", "\"launcher\" is an object");
    copy(d->lnc_console, sizeof d->lnc_console, json_string(o, "console", ""));
    copy(d->lnc_title, sizeof d->lnc_title, json_string(o, "title", ""));
    if ((v = json_get(o, "facts")) != NULL) {
        if (v->type != JSON_ARRAY || v->count > OV_LNC_FACTS)
            return fail(err, cap, v->line, "%s", "launcher.facts: a list of up to 6 facts");
        d->lnc_nfacts = 0;
        for (size_t i = 0; i < v->count; i++) {
            bool known = false;
            if (v->items[i].type != JSON_STRING) return fail(err, cap, v->items[i].line, "%s", "launcher.facts: names");
            for (size_t k = 0; k < sizeof facts / sizeof facts[0]; k++) known |= strcmp(v->items[i].string, facts[k]) == 0;
            if (!known) return fail(err, cap, v->items[i].line, "unknown launcher fact \"%s\"", v->items[i].string);
            copy(d->lnc_facts[d->lnc_nfacts++], sizeof d->lnc_facts[0], v->items[i].string);
        }
    }
    if ((v = json_get(o, "actions")) != NULL) {
        if (v->type != JSON_ARRAY || v->count > OV_LNC_ACTIONS)
            return fail(err, cap, v->line, "%s", "launcher.actions: a list of up to 4 row ids");
        for (size_t i = 0; i < v->count; i++) {
            const ov_row *r;
            if (v->items[i].type != JSON_STRING) return fail(err, cap, v->items[i].line, "%s", "launcher.actions: row ids");
            r = ov_def_find_id(d, v->items[i].string);
            if (!r) return fail(err, cap, v->items[i].line, "launcher.actions: no row \"%s\"", v->items[i].string);
            /* the action row has room for a dropdown or a segmented choice, sharing the overlay's setting */
            if ((r->type != OVR_DROPDOWN && r->type != OVR_SEGMENTED) || r->per_player || !r->ini[0] || r->source[0])
                return fail(err, cap, v->items[i].line,
                            "launcher.actions: \"%s\" is not a dropdown or segmented row with choices of its own",
                            v->items[i].string);
            copy(d->lnc_actions[d->lnc_nactions++], sizeof d->lnc_actions[0], v->items[i].string);
        }
    }
    return true;
}

bool ov_def_load(ov_def *d, const char *json, size_t len, char *err, size_t cap)
{
    json_value *root, *base;
    const json_value *o, *tabs;
    char e2[256];
    bool ok = false;
    memset(d, 0, sizeof *d);
    root = json_parse(json, len, err, cap);
    if (!root) return false;
    base = json_parse(builtins, sizeof builtins - 1, e2, sizeof e2);
    if (!base) {
        snprintf(err, cap, "built-in rows: %s", e2);
        json_free(root);
        free(root);
        return false;
    }
    if (root->type != JSON_OBJECT) { fail(err, cap, root->line, "%s", "the definition is an object"); goto done; }

    o = json_get(root, "header");
    copy(d->initials, sizeof d->initials, json_string(o, "initials", ""));
    copy(d->game, sizeof d->game, json_string(o, "game", ""));
    copy(d->title, sizeof d->title, json_string(o, "title", ""));
    d->pauses = json_bool(o, "pauses", true);
    if (!d->title[0]) { fail(err, cap, root->line, "%s", "header.title is missing"); goto done; }
    if (strlen(json_string(o, "initials", "")) > 3) { fail(err, cap, o->line, "%s", "header.initials: 2 or 3 letters"); goto done; }
    o = json_get(root, "players");
    d->max_players = (int)json_number(o, "max", 1);
    d->per_player_prompts = json_bool(o, "per_player_prompts", false);
    if (d->max_players < 1 || d->max_players > OV_MAX_PLAYERS) {
        fail(err, cap, o ? o->line : root->line, "%s", "players.max: 1 to 16");
        goto done;
    }
    o = json_get(root, "about");
    copy(d->version, sizeof d->version, json_string(o, "version", ""));
    copy(d->licences, sizeof d->licences, json_string(o, "licences", ""));
    copy(d->disclaimer, sizeof d->disclaimer, json_string(o, "disclaimer", ""));

    tabs = json_get(root, "tabs");
    if (!tabs || tabs->type != JSON_OBJECT) { fail(err, cap, root->line, "%s", "\"tabs\" is missing"); goto done; }
    for (size_t k = 0; k < tabs->count; k++) {
        bool known = false;
        for (int t = 0; t < OV_TABS; t++) known |= strcmp(tabs->keys[k], ov_tab_ids[t]) == 0;
        if (!known) { fail(err, cap, tabs->items[k].line, "unknown tab \"%s\"", tabs->keys[k]); goto done; }
    }
    for (int t = 0; t < OV_TABS; t++) {
        const json_value *list = json_get(tabs, ov_tab_ids[t]);
        d->tab_first[t] = d->nrows;
        if (!list) continue;
        if (list->type != JSON_ARRAY) { fail(err, cap, list->line, "tab \"%s\" is a list of rows", ov_tab_ids[t]); goto done; }
        for (size_t i = 0; i < list->count; i++) {
            const json_value *ro = &list->items[i];
            const char *b = json_string(ro, "builtin", NULL);
            ov_row *r;
            ov_row *rows = realloc(d->rows, (size_t)(d->nrows + 1) * sizeof *rows);
            if (!rows) { fail(err, cap, ro->line, "%s", "out of memory"); goto done; }
            d->rows = rows;
            r = &d->rows[d->nrows];
            memset(r, 0, sizeof *r);
            d->nrows++;
            r->tab = t;
            r->launcher = true;
            r->per_player = t == OV_TAB_CONTROLS;
            if (ro->type != JSON_OBJECT) { fail(err, cap, ro->line, "%s", "a row is an object"); goto done; }
            if (b) {
                const json_value *bo = json_get(base, b);
                if (!bo) { fail(err, cap, ro->line, "unknown builtin \"%s\"", b); goto done; }
                copy(r->id, sizeof r->id, b);
                copy(r->builtin, sizeof r->builtin, b);
                if (!apply_fields(r, bo, err, cap)) goto done;
            } else if (!json_get(ro, "type")) {
                fail(err, cap, ro->line, "%s", "a row has a \"type\" or a \"builtin\"");
                goto done;
            }
            if (!apply_fields(r, ro, err, cap)) goto done;
            if (r->type == OVR_TOGGLE && r->nchoices == 0) {
                r->choices = calloc(2, sizeof *r->choices);
                if (!r->choices) goto done;
                r->nchoices = 2;
                copy(r->choices[0].label, sizeof r->choices[0].label, "Off");
                copy(r->choices[0].value, sizeof r->choices[0].value, "0");
                copy(r->choices[1].label, sizeof r->choices[1].label, "On");
                copy(r->choices[1].value, sizeof r->choices[1].value, "1");
            }
            if (r->type == OVR_BINDING || r->type == OVR_ACTION || r->type == OVR_INFO || r->type == OVR_SEPARATOR ||
                r->type == OVR_TEXT)
                r->launcher = false;
            if (r->type == OVR_TEXT && (r->max < 1 || r->max > 95)) r->max = 32;
            if (r->type == OVR_BINDING || (r->type == OVR_DROPDOWN && r->source[0])) r->live = r->live || r->type == OVR_BINDING;
            if (!check_row(r, ro->line, err, cap)) goto done;
        }
        d->tab_count[t] = d->nrows - d->tab_first[t];
    }
    /* the same setting twice would fight over its value */
    for (int i = 0; i < d->nrows; i++)
        for (int j = i + 1; j < d->nrows; j++)
            if (d->rows[i].ini[0] && strcmp(d->rows[i].ini, d->rows[j].ini) == 0 && d->rows[i].per_player == d->rows[j].per_player) {
                snprintf(err, cap, "the ini key \"%s\" is used by two rows", d->rows[i].ini);
                goto done;
            }
    if (!load_launcher(d, json_get(root, "launcher"), err, cap)) goto done;
    ok = true;
done:
    json_free(root);
    free(root);
    json_free(base);
    free(base);
    if (!ok) ov_def_free(d);
    return ok;
}

void ov_def_free(ov_def *d)
{
    for (int i = 0; i < d->nrows; i++) free(d->rows[i].choices);
    free(d->rows);
    memset(d, 0, sizeof *d);
}

const ov_row *ov_def_row(const ov_def *d, int tab, int i)
{
    if (tab < 0 || tab >= OV_TABS || i < 0 || i >= d->tab_count[tab]) return NULL;
    return &d->rows[d->tab_first[tab] + i];
}

const ov_row *ov_def_find_id(const ov_def *d, const char *id)
{
    for (int i = 0; i < d->nrows; i++)
        if (strcmp(d->rows[i].id, id) == 0) return &d->rows[i];
    return NULL;
}

const ov_row *ov_def_window_mode(const ov_def *d)
{
    for (int i = 0; i < d->nrows; i++)
        if (strcmp(d->rows[i].builtin, "window_mode") == 0 && d->rows[i].ini[0] && d->rows[i].nchoices >= 2) return &d->rows[i];
    return NULL;
}

const ov_row *ov_def_find_ini(const ov_def *d, const char *ini, int *player)
{
    int p = 0, n = 0;
    const char *rest = ini;
    if (ini[0] == 'p' && sscanf(ini, "p%d_%n", &p, &n) == 1 && n > 0) rest = ini + n;
    for (int i = 0; i < d->nrows; i++) {
        const ov_row *r = &d->rows[i];
        if (r->per_player && n > 0) {
            char key[96];
            if (r->type == OVR_BINDING) {
                snprintf(key, sizeof key, "key_%s", r->id);
                if (strcmp(rest, key) == 0) { if (player) *player = p; return r; }
                snprintf(key, sizeof key, "pad_%s", r->id);
                if (strcmp(rest, key) == 0) { if (player) *player = p; return r; }
            } else if (r->ini[0] && strcmp(rest, r->ini) == 0) {
                if (player) *player = p;
                return r;
            }
        } else if (!r->per_player && r->ini[0] && strcmp(ini, r->ini) == 0) {
            if (player) *player = 0;
            return r;
        }
    }
    return NULL;
}

static void append(char *out, size_t cap, const char *s)
{
    size_t n = strlen(out);
    snprintf(out + n, cap - n, "%s", s);
}

static void append_quoted(char *out, size_t cap, const char *s)
{
    json_quote(out, cap, s);
}

bool ov_def_manifest_settings(const ov_def *d, char *out, size_t cap, int indent)
{
    char pad[32], line[1024];
    bool first = true;
    snprintf(pad, sizeof pad, "%*s", indent > 24 ? 24 : indent, "");
    out[0] = 0;
    append(out, cap, "[");
    for (int i = 0; i < d->nrows; i++) {
        const ov_row *r = &d->rows[i];
        const char *group = r->tab == OV_TAB_VIDEO ? "Video" : r->tab == OV_TAB_AUDIO ? "Audio"
                          : r->tab == OV_TAB_CONTROLS ? "Controls" : "Game";
        if (!r->launcher || r->per_player || !r->ini[0] || (r->source[0] && r->nchoices == 0)) continue;
        if (r->type != OVR_TOGGLE && r->type != OVR_SEGMENTED && r->type != OVR_DROPDOWN && r->type != OVR_SLIDER) continue;
        append(out, cap, first ? "\n" : ",\n");
        first = false;
        append(out, cap, pad);
        append(out, cap, "  {\"id\": ");
        append_quoted(out, cap, r->id[0] ? r->id : r->ini);
        append(out, cap, ", \"label\": ");
        append_quoted(out, cap, r->label);
        append(out, cap, ", \"group\": ");
        append_quoted(out, cap, group);
        if (r->help[0]) {
            append(out, cap, ", \"help\": ");
            append_quoted(out, cap, r->help);
        }
        if (r->advanced) append(out, cap, ", \"advanced\": true");
        if (r->type == OVR_SLIDER) {
            snprintf(line, sizeof line, ", \"slider\": {\"key\": ");
            append(out, cap, line);
            append_quoted(out, cap, r->ini);
            snprintf(line, sizeof line, ", \"min\": %g, \"max\": %g, \"step\": %g, \"format\": \"%%g%s\"}", r->min, r->max,
                     r->step, r->unit);
            append(out, cap, line);
        } else {
            append(out, cap, ",\n");
            append(out, cap, pad);
            append(out, cap, "   \"choices\": [");
            for (int k = 0; k < r->nchoices; k++) {
                if (k) append(out, cap, ", ");
                append(out, cap, "{\"label\": ");
                append_quoted(out, cap, r->choices[k].label);
                append(out, cap, ", \"set\": {");
                append_quoted(out, cap, r->ini);
                append(out, cap, ": ");
                append_quoted(out, cap, r->choices[k].value);
                append(out, cap, "}}");
            }
            append(out, cap, "]");
        }
        append(out, cap, ",\n");
        append(out, cap, pad);
        append(out, cap, "   \"defaults\": {");
        append_quoted(out, cap, r->ini);
        append(out, cap, ": ");
        append_quoted(out, cap, r->def);
        append(out, cap, "}}");
    }
    append(out, cap, first ? "]" : "\n");
    if (!first) {
        append(out, cap, pad);
        append(out, cap, "]");
    }
    return strlen(out) + 1 < cap;
}
