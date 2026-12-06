#include "ui/ui_prompts.h"

#include "kenney/prompts.h"
#include "ui/ui_path.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

const char *const uip_family_names[UIP_FAMILIES] = {"Keyboard", "Xbox", "PlayStation", "Switch", "Steam Deck"};
const char *const uip_family_ids[UIP_FAMILIES] = {"keyboard", "xbox", "playstation", "switch", "steamdeck"};
const char *const uip_pad_names[UIP_PAD_COUNT] = {
    "south", "east", "west", "north", "lb", "rb", "lt", "rt", "start", "back", "guide", "l3", "r3",
    "dpad", "dpad_up", "dpad_down", "dpad_left", "dpad_right", "dpad_horizontal", "dpad_vertical",
    "stick_l", "stick_l_up", "stick_l_down", "stick_l_left", "stick_l_right",
    "stick_r", "stick_r_up", "stick_r_down", "stick_r_left", "stick_r_right",
};

_Static_assert(UIP_PAD_INPUTS == UIP_PAD_COUNT, "libs/kenney/prompts.h and ui_prompts.h disagree on the pad inputs");

int uip_family_from_id(const char *id)
{
    for (int i = 0; i < UIP_FAMILIES; i++)
        if (strcmp(id, uip_family_ids[i]) == 0) return i;
    return -1;
}

int uip_pad_from_name(const char *name)
{
    for (int i = 0; i < UIP_PAD_COUNT; i++)
        if (strcmp(name, uip_pad_names[i]) == 0) return i;
    return -1;
}

int uip_pad_icon(int family, int pad)
{
    int f = family <= UIP_FAMILY_KEYBOARD || family >= UIP_FAMILIES ? 0 : family - 1;
    if (pad < 0 || pad >= UIP_PAD_COUNT) return -1;
    return uip_family_icons[f][pad];
}

int uip_hint_icons(int family, int hint, int icons[2])
{
    if (family == UIP_FAMILY_KEYBOARD) {
        static const int keys[UIP_HINTS][2] = {
            {UIP_KEYBOARD_ARROW_UP, UIP_KEYBOARD_ARROW_DOWN}, {UIP_KEYBOARD_ARROW_LEFT, UIP_KEYBOARD_ARROW_RIGHT},
            {UIP_KEYBOARD_Q, -1}, {UIP_KEYBOARD_E, -1}, {UIP_KEYBOARD_NUMPAD_ENTER, -1}, {UIP_KEYBOARD_ESCAPE, -1},
            {UIP_KEYBOARD_R, -1}, {UIP_KEYBOARD_SPACE_ICON, -1},
        };
        icons[0] = keys[hint][0];
        icons[1] = keys[hint][1];
    } else {
        static const int pads[UIP_HINTS] = {UIP_PAD_DPAD_VERTICAL, UIP_PAD_DPAD_HORIZONTAL, UIP_PAD_LB, UIP_PAD_RB,
                                            UIP_PAD_SOUTH, UIP_PAD_EAST, UIP_PAD_WEST, UIP_PAD_NORTH};
        icons[0] = uip_pad_icon(family, pads[hint]);
        icons[1] = -1;
    }
    return icons[1] >= 0 ? 2 : 1;
}

int uip_key_icon(const char *name)
{
    static const struct { const char *name; int icon; } mouse[] = {
        {"Mouse Left", UIP_MOUSE_LEFT}, {"Mouse Right", UIP_MOUSE_RIGHT}, {"Mouse Middle", UIP_MOUSE_SCROLL},
        {"Mouse X1", UIP_MOUSE_SIDE_BACK}, {"Mouse X2", UIP_MOUSE_SIDE_FORWARD},
    };
    for (size_t i = 0; i < sizeof mouse / sizeof mouse[0]; i++)
        if (strcmp(name, mouse[i].name) == 0) return mouse[i].icon;
    return -1;
}

/* ---- drawing, with a cache of rendered sizes ---- */

#define ICON_CACHE 256

typedef struct {
    int icon, size;     /* size in pixels (0: free) */
    int sub;            /* quarter-pixel offsets, x and y */
    uint8_t *shape, *highlight;   /* size x size coverage, the second NULL when the icon has none */
} icon_entry;

static icon_entry icache[ICON_CACHE];
static int icache_next;

void uip_flush(void)
{
    for (int i = 0; i < ICON_CACHE; i++) {
        free(icache[i].shape);
        free(icache[i].highlight);
    }
    memset(icache, 0, sizeof icache);
    icache_next = 0;
}

size_t uip_cache_bytes(void)
{
    size_t n = sizeof icache;
    for (int i = 0; i < ICON_CACHE; i++)
        n += (size_t)icache[i].size * icache[i].size * ((icache[i].shape != NULL) + (icache[i].highlight != NULL));
    return n;
}

static const icon_entry *render(int icon, int size, float ox, float oy, int sub)
{
    const uip_icon *ic = &uip_icons[icon];
    icon_entry *e;
    ui_path layers[2];
    int used[2] = {0, 0};
    float s = (float)size / (64.0f * 16.0f);
    const int16_t *co = uip_coords + ic->first_coord;
    for (int i = 0; i < ICON_CACHE; i++)
        if (icache[i].size == size && icache[i].icon == icon && icache[i].sub == sub) return &icache[i];
    e = &icache[icache_next];
    icache_next = (icache_next + 1) % ICON_CACHE;
    free(e->shape);
    free(e->highlight);
    memset(e, 0, sizeof *e);
    for (int l = 0; l < 2; l++)
        if (!ui_path_begin(&layers[l], size, size)) return e;
    for (uint32_t k = 0; k < ic->nops; k++) {
        uint8_t op = uip_ops[ic->first_op + k];
        ui_path *p = &layers[(op >> 2) & 1];
        used[(op >> 2) & 1] = 1;
        switch (op & 3) {
        case 0: ui_path_move(p, co[0] * s + ox, co[1] * s + oy); co += 2; break;
        case 1: ui_path_line(p, co[0] * s + ox, co[1] * s + oy); co += 2; break;
        default: ui_path_quad(p, co[0] * s + ox, co[1] * s + oy, co[2] * s + ox, co[3] * s + oy); co += 4; break;
        }
    }
    e->icon = icon;
    e->size = size;
    e->sub = sub;
    e->shape = calloc((size_t)size * size, 1);
    e->highlight = used[1] ? calloc((size_t)size * size, 1) : NULL;
    ui_path_end(&layers[0], e->shape ? e->shape : NULL, 0);
    if (e->highlight) ui_path_end(&layers[1], e->highlight, 0);
    else ui_path_end(&layers[1], NULL, 0);
    return e;
}

void uip_draw(canvas *c, int icon, float x, float y, float size, ui_color shape, ui_color highlight)
{
    int isize = (int)lrintf(size), ix = (int)floorf(x), iy = (int)floorf(y);
    int sx = (int)((x - ix) * 4) & 3, sy = (int)((y - iy) * 4) & 3;
    const icon_entry *e;
    if (icon < 0 || icon >= UIP_ICONS || isize <= 0) return;
    e = render(icon, isize, sx * 0.25f, sy * 0.25f, sx | sy << 2);
    if (e->shape) canvas_mask(c, e->shape, isize, isize, ix, iy, shape);
    if (e->highlight) canvas_mask(c, e->highlight, isize, isize, ix, iy, highlight);
}
