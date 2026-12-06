/* The OpenGL 4.5 renderer: replays NVN command lists on the main thread (which owns the GL
   context) while the game waits, and shows presented frames. */
#ifndef PEN_GPU_RENDERER_H
#define PEN_GPU_RENDERER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* After the window is open: loads GL, sets up, and becomes NVN's backend. */
bool renderer_init(char *msg, size_t cap);
/* Main thread: handles the game's requests for up to timeout_ms. */
void renderer_service(int timeout_ms);
/* The in-game menu: an RGBA image shown centred over the game (NULL hides it). */
void renderer_set_overlay(const uint8_t *rgba, int w, int h);
/* The F1 overlay (platform/overlay_host.h, ovh_compose): a dim of dim[4] (RGBA, alpha 0: none) over the
   whole window, then the RGBA layer (straight alpha) at x, y, 1:1; changed uploads its pixels again.
   NULL hides it and frees its texture. */
void renderer_set_overlay_layer(const uint8_t *rgba, int x, int y, int w, int h, const uint8_t dim[4], bool changed);
/* Saves the next frame shown, overlay included, to a BMP file (development screenshots). */
void renderer_capture_next(const char *path);
/* Shows the last frame again (with the overlay), for while the game is paused. */
void renderer_redraw(void);
/* After a picture setting changed while the game is paused (the menu): its last frame drawn again with it.
   False when there was no recorded frame to draw again (the caller lets the game draw one instead). */
bool renderer_refresh(void);
/* Uploads the game's 8-bit sheets again, for a new Button Style (gpu/buttons.h). */
void renderer_reload_sheets(void);
/* Smooth (linear) or sharp (nearest) scaling of the game's picture to the window. */
void renderer_set_smooth(bool smooth);
/* The internal resolution, 1 (Original) or 2 (High) times the game's: before the game starts (render targets keep the
   scale they were made with). */
void renderer_set_scale(int scale);
/* The picture's shape, w:h (16:9 is the game's): wider screens show more of the stage. Before the game
   makes its render targets. */
void renderer_set_aspect(int w, int h);
/* Improved Fonts and the Sprite Filter: at a higher internal resolution, the game's font (SHARP_TEXT)
   or every sprite and background sheet (SHARP_ALL) is drawn texel for texel, crisp, instead of
   through the game's own blur. */
enum { SHARP_OFF, SHARP_TEXT, SHARP_ALL };
void renderer_set_sharp(int mode);
/* Frames per second to show: 0 = the game's own; more adds in-between frames (live). */
void renderer_set_frame_rate(int fps);
/* The game's own nominal frame rate (60, 30 or 20; 0 before its first frames), not a dip's measure. */
int renderer_game_fps(void);
/* Releases anything waiting on the renderer (the game is stopping) and frees GL objects. */
void renderer_shutdown(void);
/* Development (frame stepping): the game frames presented so far, and the picture on screen saved as a BMP. */
unsigned renderer_frames(void);
bool renderer_save_screen(const char *path);

#endif
