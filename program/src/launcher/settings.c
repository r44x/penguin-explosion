#include "launcher/settings.h"
#include "gpu/buttons.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *const settings_language_names[SETTINGS_LANGUAGES] = {
    "Japanese", "English (US)", "French", "German", "Italian", "Spanish", "Chinese", "Korean", "Dutch",
    "Portuguese", "Russian", "Taiwanese", "English (UK)", "French (Canada)", "Spanish (Latin America)",
    "Chinese (Simplified)", "Chinese (Traditional)", "Portuguese (Brazil)"};

const char *const settings_action_ids[14] = {"up", "down", "left", "right", "a", "b", "x", "y",
                                             "l", "r", "zl", "zr", "plus", "minus"};

static int clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

void settings_read(const config *c, game_settings *s)
{
    memset(s, 0, sizeof *s);
    s->fullscreen = atoi(config_get(c, "video_fullscreen", "0")) != 0;
    s->vsync = atoi(config_get(c, "video_vsync", "1")) != 0;
    s->smooth = atoi(config_get(c, "video_smooth", "1")) != 0;
    s->scale = clamp(atoi(config_get(c, "video_scale", "1")), 1, 2);   /* 3x and 4x were dropped */
    s->improved_fonts = atoi(config_get(c, "video_improved_fonts", "1")) != 0;
    s->sharp_sprites = atoi(config_get(c, "video_sharp_sprites", "0")) != 0;
    s->frame_rate = atoi(config_get(c, "video_frame_rate", "0"));
    if (s->frame_rate != 60 && s->frame_rate != 120 && s->frame_rate != 240 && s->frame_rate != 360) s->frame_rate = 0;
    s->aspect = atoi(config_get(c, "video_aspect", "0"));
    if (s->aspect < 0 || s->aspect >= SETTINGS_ASPECTS) s->aspect = 0;
    s->volume = clamp(atoi(config_get(c, "audio_volume", "100")), 0, 100);
    s->button_style = atoi(config_get(c, "controls_button_style", "0"));
    if (s->button_style < 0 || s->button_style >= BUTTONS_STYLES) s->button_style = BUTTONS_SWITCH;
    s->language = atoi(config_get(c, "game_language", "1"));
    if (s->language < 0 || s->language >= SETTINGS_LANGUAGES) s->language = 1;
    s->docked = atoi(config_get(c, "game_docked", "1")) != 0;
    snprintf(s->player, sizeof s->player, "%s", config_get(c, "player_name", "Player"));
    if (!s->player[0]) snprintf(s->player, sizeof s->player, "Player");
    s->native = atoi(config_get(c, "recomp_native", "1")) != 0;
}

bool settings_migrate_keys(config *c)
{
    bool changed = false;
    for (int i = 0; i < 14; i++) {
        char old[24], now[24];
        const char *v;
        snprintf(old, sizeof old, "key_%s", settings_action_ids[i]);
        snprintf(now, sizeof now, "p1_key_%s", settings_action_ids[i]);
        v = config_get(c, old, NULL);
        if (!v) continue;
        if (!config_get(c, now, NULL) && strcmp(v, "(none)") != 0) config_set(c, now, v);
        config_unset(c, old);
        changed = true;
    }
    return changed;
}

int settings_language_pick(int lang, uint32_t languages)
{
    if (lang < 0 || lang >= SETTINGS_LANGUAGES) lang = 1;
    if (!languages || (languages >> lang & 1)) return lang;
    if (languages >> 1 & 1) return 1;   /* American English */
    for (int l = 0; l < SETTINGS_LANGUAGES; l++)
        if (languages >> l & 1) return l;
    return lang;
}
