/* The game window (SDL3): an OpenGL 4.5 core context, events, swaps. Used from the main thread. */
#ifndef PEN_PLATFORM_WINDOW_H
#define PEN_PLATFORM_WINDOW_H

#include <stdbool.h>
#include <stddef.h>

typedef void (*win_glproc)(void);

bool win_open(const char *title, int w, int h, bool debug_gl, char *msg, size_t cap);
void win_close(void);
/* Handles pending events; false once the user closed the window. */
bool win_pump(void);
void win_swap(void);
/* Sees every event first (an SDL_Event *); returning true keeps it from the game's input and the
   menu keys below (the in-game overlay, platform/overlay_host.h). F11 and closing come before it. */
void win_set_event_hook(bool (*hook)(void *sdl_event));
/* The SDL_Window (the overlay's file dialogs and text input) and its size in pixels. */
void *win_sdl_window(void);
void win_pixel_size(int *w, int *h);

/* Keys for the in-game menu, pressed since the last call (then cleared). */
enum { WIN_KEY_F1 = 1, WIN_KEY_UP = 2, WIN_KEY_DOWN = 4, WIN_KEY_LEFT = 8, WIN_KEY_RIGHT = 16, WIN_KEY_ENTER = 32, WIN_KEY_ESCAPE = 64,
       WIN_KEY_TAB = 128, WIN_KEY_BACKSPACE = 256 };
unsigned win_keys_pressed(void);
/* The mouse since the last call, for the game's pages (the overlay takes its own while open): where it
   is in the window's pixels, whether it moved, a left click (at x, y), the wheel's steps (up > 0). */
typedef struct { float x, y; bool moved, clicked; float wheel; } win_mouse;
void win_take_mouse(win_mouse *m);
bool win_fullscreen(void);
void win_set_fullscreen(bool on);
/* Full screen as a borderless window over the display (no mode change, no blink); any SDL window. */
struct SDL_Window;
bool win_is_borderless(struct SDL_Window *w);
void win_set_borderless(struct SDL_Window *w, bool on);
/* The window's shape, w:h, keeping its height (only when windowed and not maximised). */
void win_set_shape(int w, int h);
void win_set_vsync(bool on);
/* The refresh rate of the window's display in Hz (0 if unknown). */
int win_refresh_rate(void);

/* Keys as codes that stay the same across keyboard layouts (SDL scancodes): the last one pressed
   since the previous call (-1 if none), their names, and back. */
int win_last_key(void);
const char *win_key_name(int key);
int win_key_from_name(const char *name);   /* -1 if unknown */
#define WIN_KEY_CODE_ESCAPE 41

/* Text typed while text entry is on (UTF-8, taken and cleared by win_take_text). */
void win_text_entry(bool on);
void win_take_text(char *out, size_t cap);

/* The system's folder picker, asynchronous: win_pick_folder starts it; win_picked_folder returns
   0 while it's open, 1 with the folder, -1 if cancelled. */
void win_pick_folder(void);
int win_picked_folder(char *out, size_t cap);
/* Shows a folder in the system's file manager. */
bool win_open_folder(const char *path);
void win_drawable_size(int *w, int *h);
win_glproc win_gl_proc(const char *name);

#endif
