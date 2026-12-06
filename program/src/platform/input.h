/* Controller input (SDL3): the first connected gamepad plus the keyboard, as one Switch Pro
   Controller. Gamepad buttons map by position by default: the bottom face button is the Switch's B,
   the right one A, the left one Y, the top one X (as on a Switch controller, whatever the labels
   say); or by label. Default keyboard: arrows = D-pad, X = A, Z = B, S = X, A = Y, Q = L, W = R,
   1 = ZL, 2 = ZR, Enter = Plus, Backspace = Minus; the in-game menu rebinds them. Used from the
   main thread. */
#ifndef PEN_PLATFORM_INPUT_H
#define PEN_PLATFORM_INPUT_H

#include "hos/hid_input.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Keyboard actions, in this order: Up Down Left Right A B X Y L R ZL ZR Plus Minus. */
#define INPUT_KEYS 14
void input_default_keys(int keys[INPUT_KEYS]);
/* The keyboard bindings (SDL scancodes). */
void input_configure(const int keys[INPUT_KEYS]);
/* The same by name, as the overlay saves them (SDL's scancode names: "X", "Return"); an empty or
   unknown name leaves the action without a key. */
void input_configure_names(const char *const names[INPUT_KEYS]);
/* The gamepad's bindings by name, as the overlay saves them: a button ("south", "east", "lb", "start",
   "dpad_up" ...), a trigger ("lt", "rt") or a stick direction ("stick_l_up" ...); empty: none. By
   default the gamepad acts by position, as a Switch controller (right = A, bottom = B), whatever is
   printed on its buttons. The sticks and their clicks always stay the Switch's sticks. */
void input_configure_pad(const char *const names[INPUT_KEYS]);

/* Every SDL event the window receives (an SDL_Event *). */
void input_event(const void *sdl_event);
void input_read(pad_state *out);
void input_close(void);
/* For the pages' prompts: whether the gamepad was used last (rather than the keyboard), and the
   controller inputs acting as A and B, by the overlay's names ("east", "south", "lt" ...). */
bool input_pad_used(void);
void input_pad_buttons(const char **ok, const char **back);

/* Development (PEN_PAD_SCRIPT): a virtual SDL gamepad that becomes the controller, and its buttons for
   a moment of a page: script "<page>/<ms>:<button>,..." (pages counted from 1, ms since the page opened,
   SDL's button names: a = the bottom face button, b = the right one, dpup, dpdown...). */
bool input_virtual_attach(void);
void input_virtual_script(const char *script, int page, uint64_t ms);
bool input_virtual_active(void);

#endif
