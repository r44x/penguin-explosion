/* Button prompts: Kenney's Input Prompts (CC0, libs/kenney/prompts.h) for the keyboard and four
   controller families, drawn from their outlines at any size in two colours (the shape, and the
   highlighted part such as the pressed side of a D-pad). The prompt family follows the device the
   player last used (decided by the window code, platform/overlay_host.c). */
#ifndef PEN_UI_PROMPTS_H
#define PEN_UI_PROMPTS_H

#include "ui/ui_canvas.h"

#include <stdbool.h>
#include <stddef.h>

enum { UIP_FAMILY_KEYBOARD, UIP_FAMILY_XBOX, UIP_FAMILY_PLAYSTATION, UIP_FAMILY_SWITCH, UIP_FAMILY_STEAMDECK,
       UIP_FAMILIES };

/* The pad inputs, by position (south is the bottom face button), in the order of the icon table. */
enum {
    UIP_PAD_SOUTH, UIP_PAD_EAST, UIP_PAD_WEST, UIP_PAD_NORTH, UIP_PAD_LB, UIP_PAD_RB, UIP_PAD_LT, UIP_PAD_RT,
    UIP_PAD_START, UIP_PAD_BACK, UIP_PAD_GUIDE, UIP_PAD_L3, UIP_PAD_R3,
    UIP_PAD_DPAD, UIP_PAD_DPAD_UP, UIP_PAD_DPAD_DOWN, UIP_PAD_DPAD_LEFT, UIP_PAD_DPAD_RIGHT,
    UIP_PAD_DPAD_HORIZONTAL, UIP_PAD_DPAD_VERTICAL,
    UIP_PAD_STICK_L, UIP_PAD_STICK_L_UP, UIP_PAD_STICK_L_DOWN, UIP_PAD_STICK_L_LEFT, UIP_PAD_STICK_L_RIGHT,
    UIP_PAD_STICK_R, UIP_PAD_STICK_R_UP, UIP_PAD_STICK_R_DOWN, UIP_PAD_STICK_R_LEFT, UIP_PAD_STICK_R_RIGHT,
    UIP_PAD_COUNT
};

/* The overlay's own controls, as hints and on its buttons. */
enum { UIP_HINT_MOVE, UIP_HINT_CHANGE, UIP_HINT_TAB_PREV, UIP_HINT_TAB_NEXT, UIP_HINT_SELECT, UIP_HINT_CLOSE,
       UIP_HINT_RESET, UIP_HINT_APPLY, UIP_HINTS };

extern const char *const uip_family_names[UIP_FAMILIES];      /* "Keyboard", "Xbox" ... */
extern const char *const uip_family_ids[UIP_FAMILIES];        /* "keyboard", "xbox" ... (the ini) */
extern const char *const uip_pad_names[UIP_PAD_COUNT];        /* "south", "lb", "stick_l_up" ... */

int uip_family_from_id(const char *id);   /* -1 if unknown */
int uip_pad_from_name(const char *name);  /* -1 if unknown */

/* The icons for a hint in a family: up to two, returned count. */
int uip_hint_icons(int family, int hint, int icons[2]);
/* The icon of a pad input in a controller family (keyboard: the Xbox one). */
int uip_pad_icon(int family, int pad);
/* The icon of a keyboard key or mouse button by its binding name ("Q", "Escape", "Mouse Left"),
   or -1 when it is shown as a keycap with text. */
int uip_key_icon(const char *name);

/* Draws an icon size x size with its top left at (x, y). */
void uip_draw(canvas *c, int icon, float x, float y, float size, ui_color shape, ui_color highlight);
void uip_flush(void);
/* What the prompt cache holds now, in bytes. */
size_t uip_cache_bytes(void);

#endif
