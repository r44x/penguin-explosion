#include "platform/window.h"

#include "platform/icon_data.h"
#include "platform/input.h"

#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static SDL_Window *window;
static SDL_GLContext context;
static unsigned keys_pressed;
static int last_key = -1;
static char typed[64];
static volatile int pick_state;   /* 0 none, 1 open, 2 picked, 3 cancelled */
static char picked[1024];
static bool (*event_hook)(void *sdl_event);
static win_mouse mouse;      /* since the last win_take_mouse */
/* the canvas window (the launcher): SDL's 2D renderer and its two streaming textures */
static SDL_Renderer *ren;
static SDL_Texture *tex, *layer_tex;
static int tex_w, tex_h, layer_w, layer_h;
static char capture_path[1024];
static bool capture_ok;

static void set_icon(void)
{
    /* the Prinny icon (resources/penguin.png) */
    SDL_Surface *icon = SDL_CreateSurfaceFrom(PEN_ICON_SIZE, PEN_ICON_SIZE, SDL_PIXELFORMAT_RGBA32, (void *)pen_icon_rgba,
                                              PEN_ICON_SIZE * 4);
    if (icon) {
        SDL_SetWindowIcon(window, icon);
        SDL_DestroySurface(icon);
    }
}

bool win_open(const char *title, int w, int h, bool debug_gl, char *msg, size_t cap)
{
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        snprintf(msg, cap, "SDL can't start: %s", SDL_GetError());
        return false;
    }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 4);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 5);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
    if (debug_gl)
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_DEBUG_FLAG);
    /* PEN_HIDDEN=1 (development, the deep test): the window is never shown; the game still draws
       into its own render targets, and screenshots read those. */
    window = SDL_CreateWindow(title, w, h, SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY |
                                               (getenv("PEN_HIDDEN") ? SDL_WINDOW_HIDDEN : 0));
    if (!window) {
        snprintf(msg, cap, "can't open the window: %s", SDL_GetError());
        SDL_Quit();
        return false;
    }
    set_icon();
    context = SDL_GL_CreateContext(window);
    if (!context) {
        snprintf(msg, cap, "OpenGL 4.5 isn't available: %s", SDL_GetError());
        SDL_DestroyWindow(window);
        window = NULL;
        SDL_Quit();
        return false;
    }
    SDL_GL_MakeCurrent(window, context);
    SDL_GL_SetSwapInterval(1);
    return true;
}

bool win_open_canvas(const char *title, int w, int h, char *msg, size_t cap)
{
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        snprintf(msg, cap, "SDL can't start: %s", SDL_GetError());
        return false;
    }
    window = SDL_CreateWindow(title, w, h, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY |
                                               (getenv("PEN_HIDDEN") ? SDL_WINDOW_HIDDEN : 0));
    if (window) ren = SDL_CreateRenderer(window, NULL);
    if (!window || !ren) {
        snprintf(msg, cap, "can't open the window: %s", SDL_GetError());
        if (window) SDL_DestroyWindow(window);
        window = NULL;
        SDL_Quit();
        return false;
    }
    set_icon();
    SDL_SetRenderVSync(ren, 1);
    return true;
}

void win_close(void)
{
    input_close();
    if (tex) SDL_DestroyTexture(tex);
    if (layer_tex) SDL_DestroyTexture(layer_tex);
    if (ren) SDL_DestroyRenderer(ren);
    tex = layer_tex = NULL;
    tex_w = tex_h = layer_w = layer_h = 0;
    ren = NULL;
    if (context) SDL_GL_DestroyContext(context);
    if (window) SDL_DestroyWindow(window);
    context = NULL;
    window = NULL;
    SDL_Quit();
}

bool win_pump(void)
{
    SDL_Event e;
    bool open = true;
    while (SDL_PollEvent(&e)) {
        if (e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_F11 && !e.key.repeat) {
            win_set_borderless(window, !win_is_borderless(window));   /* in the overlay too */
            continue;
        }
        /* the hook first, a close request too: the launcher asks before it closes (it keeps the event) */
        if (event_hook && event_hook(&e)) continue;   /* the overlay's: the game never sees it */
        if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
            open = false;
            continue;
        }
        input_event(&e);
        if (e.type == SDL_EVENT_MOUSE_MOTION || e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_WHEEL) {
            /* in the window's pixels, as everything drawn (a high-density display has more than its points) */
            float d = SDL_GetWindowPixelDensity(window);
            if (d <= 0) d = 1;
            if (e.type == SDL_EVENT_MOUSE_MOTION) {
                mouse.x = e.motion.x * d;
                mouse.y = e.motion.y * d;
                mouse.moved = true;
            } else if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.button == SDL_BUTTON_LEFT) {
                mouse.x = e.button.x * d;
                mouse.y = e.button.y * d;
                mouse.clicked = true;
            } else if (e.type == SDL_EVENT_MOUSE_WHEEL) {
                mouse.wheel += e.wheel.y;
            }
        }
        if (e.type == SDL_EVENT_TEXT_INPUT) {
            size_t n = strlen(typed);
            snprintf(typed + n, sizeof typed - n, "%s", e.text.text);
        } else if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat) {
            last_key = (int)e.key.scancode;
            switch (e.key.key) {
            case SDLK_F1: keys_pressed |= WIN_KEY_F1; break;
            case SDLK_UP: keys_pressed |= WIN_KEY_UP; break;
            case SDLK_DOWN: keys_pressed |= WIN_KEY_DOWN; break;
            case SDLK_LEFT: keys_pressed |= WIN_KEY_LEFT; break;
            case SDLK_RIGHT: keys_pressed |= WIN_KEY_RIGHT; break;
            case SDLK_RETURN: case SDLK_KP_ENTER: keys_pressed |= WIN_KEY_ENTER; break;
            case SDLK_SPACE: if (!SDL_TextInputActive(window)) keys_pressed |= WIN_KEY_ENTER; break;
            case SDLK_ESCAPE: keys_pressed |= WIN_KEY_ESCAPE; break;
            case SDLK_BACKSPACE: keys_pressed |= WIN_KEY_BACKSPACE; break;
            case SDLK_TAB: keys_pressed |= WIN_KEY_TAB; break;
            default: break;
            }
        }
    }
    return open;
}

void win_swap(void) { SDL_GL_SwapWindow(window); }

void win_set_event_hook(bool (*hook)(void *sdl_event)) { event_hook = hook; }
void *win_sdl_window(void) { return window; }

void win_pixel_size(int *w, int *h)
{
    *w = *h = 0;
    if (window) SDL_GetWindowSizeInPixels(window, w, h);
}

void win_take_mouse(win_mouse *m)
{
    *m = mouse;
    mouse.moved = mouse.clicked = false;
    mouse.wheel = 0;
}

unsigned win_keys_pressed(void)
{
    unsigned k = keys_pressed;
    keys_pressed = 0;
    return k;
}

/* Full screen is a borderless window over the whole display, not SDL's full-screen mode: the display
   doesn't change modes, so switching never blinks. It is one pixel taller than the display, so the
   graphics driver doesn't take an OpenGL window that exactly covers it for an exclusive full screen
   (which also blinks). The windowed size and place are kept in the window's properties. */
#define PROP_FULL "pen.borderless"
#define PROP_X "pen.windowed.x"
#define PROP_Y "pen.windowed.y"
#define PROP_W "pen.windowed.w"
#define PROP_H "pen.windowed.h"
#define PROP_MAX "pen.windowed.maximized"

bool win_is_borderless(SDL_Window *w)
{
    return w && SDL_GetBooleanProperty(SDL_GetWindowProperties(w), PROP_FULL, false);
}

void win_set_borderless(SDL_Window *w, bool on)
{
    SDL_PropertiesID p;
    SDL_Rect r;
    int x, y, ww, wh;
    if (!w || win_is_borderless(w) == on) return;
    p = SDL_GetWindowProperties(w);
    if (on) {
        bool max = (SDL_GetWindowFlags(w) & SDL_WINDOW_MAXIMIZED) != 0;
        if (!SDL_GetDisplayBounds(SDL_GetDisplayForWindow(w), &r)) return;
        if (max) SDL_RestoreWindow(w);
        SDL_GetWindowPosition(w, &x, &y);
        SDL_GetWindowSize(w, &ww, &wh);
        SDL_SetNumberProperty(p, PROP_X, x);
        SDL_SetNumberProperty(p, PROP_Y, y);
        SDL_SetNumberProperty(p, PROP_W, ww);
        SDL_SetNumberProperty(p, PROP_H, wh);
        SDL_SetBooleanProperty(p, PROP_MAX, max);
        SDL_SetBooleanProperty(p, PROP_FULL, true);
        SDL_SetWindowBordered(w, false);
        SDL_SetWindowResizable(w, false);
        SDL_SetWindowPosition(w, r.x, r.y);
        SDL_SetWindowSize(w, r.w, r.h + 1);
    } else {
        SDL_SetBooleanProperty(p, PROP_FULL, false);
        SDL_SetWindowBordered(w, true);
        SDL_SetWindowResizable(w, true);
        SDL_SetWindowSize(w, (int)SDL_GetNumberProperty(p, PROP_W, 1280), (int)SDL_GetNumberProperty(p, PROP_H, 720));
        SDL_SetWindowPosition(w, (int)SDL_GetNumberProperty(p, PROP_X, SDL_WINDOWPOS_CENTERED),
                              (int)SDL_GetNumberProperty(p, PROP_Y, SDL_WINDOWPOS_CENTERED));
        if (SDL_GetBooleanProperty(p, PROP_MAX, false)) SDL_MaximizeWindow(w);
    }
}

bool win_fullscreen(void) { return win_is_borderless(window); }

void win_set_fullscreen(bool on) { win_set_borderless(window, on); }

void win_set_shape(int w, int h)
{
    int cw, ch;
    /* windowed and not maximised: keep the height, change the width (a full screen just letterboxes) */
    if (!window || w <= 0 || h <= 0 || win_is_borderless(window) || (SDL_GetWindowFlags(window) & SDL_WINDOW_MAXIMIZED)) return;
    if (!SDL_GetWindowSize(window, &cw, &ch) || ch <= 0 || cw * h == ch * w) return;
    SDL_SetWindowSize(window, ch * w / h, ch);
}

void win_set_vsync(bool on)
{
    if (ren) SDL_SetRenderVSync(ren, on ? 1 : 0);
    else SDL_GL_SetSwapInterval(on ? 1 : 0);
}

/* ---- the canvas window (the launcher) ---- */

/* A streaming texture of w x h, made again only when the size changes. */
static SDL_Texture *texture_of(SDL_Texture **t, int *tw, int *th, int w, int h, bool *fresh)
{
    if (*t && *tw == w && *th == h) return *t;
    if (*t) SDL_DestroyTexture(*t);
    *t = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STREAMING, w, h);   /* RGBA bytes */
    *tw = w;
    *th = h;
    if (fresh) *fresh = true;
    return *t;
}

void win_present_frame(const win_frame *f)
{
    int ow, oh;
    if (!ren) return;
    SDL_GetCurrentRenderOutputSize(ren, &ow, &oh);
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_NONE);
    SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
    SDL_RenderClear(ren);
    if (f->rgba && f->w > 0 && f->h > 0 && texture_of(&tex, &tex_w, &tex_h, f->w, f->h, NULL)) {
        float scale = (float)ow / (float)f->w < (float)oh / (float)f->h ? (float)ow / (float)f->w : (float)oh / (float)f->h;
        SDL_FRect dst;
        dst.w = (float)f->w * scale;
        dst.h = (float)f->h * scale;
        dst.x = ((float)ow - dst.w) / 2;
        dst.y = ((float)oh - dst.h) / 2;
        SDL_SetTextureScaleMode(tex, f->smooth ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST);
        SDL_UpdateTexture(tex, NULL, f->rgba, f->w * 4);
        SDL_RenderTexture(ren, tex, NULL, &dst);
    }
    if (f->dim_a) {
        SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
        SDL_SetRenderDrawColor(ren, f->dim_r, f->dim_g, f->dim_b, f->dim_a);
        SDL_RenderFillRect(ren, NULL);
    }
    if (f->layer && f->lw > 0 && f->lh > 0) {
        bool fresh = false;
        if (texture_of(&layer_tex, &layer_w, &layer_h, f->lw, f->lh, &fresh)) {
            SDL_FRect dst = {(float)f->lx, (float)f->ly, (float)f->lw, (float)f->lh};
            if (fresh) {
                SDL_SetTextureBlendMode(layer_tex, SDL_BLENDMODE_BLEND);   /* straight alpha */
                SDL_SetTextureScaleMode(layer_tex, SDL_SCALEMODE_NEAREST);
            }
            if (fresh || f->layer_changed) SDL_UpdateTexture(layer_tex, NULL, f->layer, f->lw * 4);
            SDL_RenderTexture(ren, layer_tex, NULL, &dst);
        }
    } else if (layer_tex) {
        SDL_DestroyTexture(layer_tex);
        layer_tex = NULL;
    }
    if (capture_path[0]) {
        SDL_Surface *shot = SDL_RenderReadPixels(ren, NULL);
        capture_ok = shot && SDL_SaveBMP(shot, capture_path);
        SDL_DestroySurface(shot);
        capture_path[0] = 0;
    }
    SDL_RenderPresent(ren);
}

void win_capture_next(const char *path)
{
    snprintf(capture_path, sizeof capture_path, "%s", path);
    capture_ok = false;
}

bool win_capture_ok(void) { return capture_ok; }

float win_display_scale(void)
{
    float s = window ? SDL_GetWindowDisplayScale(window) : 1.0f;
    return s > 0 ? s : 1.0f;
}

float win_pixel_density(void)
{
    float d = window ? SDL_GetWindowPixelDensity(window) : 1.0f;
    return d > 0 ? d : 1.0f;
}

void win_set_size(int w, int h, int min_w, int min_h)
{
    if (!window) return;
    SDL_SetWindowMinimumSize(window, min_w, min_h);
    if (!win_fullscreen()) {
        SDL_SetWindowSize(window, w, h);
        SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
    }
}

int win_refresh_rate(void)
{
    const SDL_DisplayMode *m = window ? SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window)) : NULL;
    return m ? (int)(m->refresh_rate + 0.5f) : 0;
}

int win_last_key(void)
{
    int k = last_key;
    last_key = -1;
    return k;
}

const char *win_key_name(int key)
{
    const char *n = key > 0 ? SDL_GetScancodeName((SDL_Scancode)key) : "";
    return n && *n ? n : "(none)";
}

int win_key_from_name(const char *name)
{
    SDL_Scancode s = name && *name ? SDL_GetScancodeFromName(name) : SDL_SCANCODE_UNKNOWN;
    return s == SDL_SCANCODE_UNKNOWN ? -1 : (int)s;
}

void win_text_entry(bool on)
{
    typed[0] = 0;
    if (on) SDL_StartTextInput(window);
    else SDL_StopTextInput(window);
}

void win_take_text(char *out, size_t cap)
{
    snprintf(out, cap, "%s", typed);
    typed[0] = 0;
}

/* SDL may call this on another thread: it only fills picked, then sets the state. */
static void SDLCALL folder_picked(void *user, const char *const *files, int filter)
{
    (void)user;
    (void)filter;
    if (files && files[0]) {
        snprintf(picked, sizeof picked, "%s", files[0]);
        pick_state = 2;
    } else {
        pick_state = 3;
    }
}

void win_pick_folder(void)
{
    if (pick_state == 1) return;
    pick_state = 1;
    SDL_ShowOpenFolderDialog(folder_picked, NULL, window, NULL, false);
}

int win_picked_folder(char *out, size_t cap)
{
    int s = pick_state;
    if (s == 2) { snprintf(out, cap, "%s", picked); pick_state = 0; return 1; }
    if (s == 3) { pick_state = 0; return -1; }
    return 0;
}

bool win_open_folder(const char *path)
{
    char url[1100];
    size_t n;
    snprintf(url, sizeof url, "file:///%s", path[0] == '/' ? path + 1 : path);
    for (n = 0; url[n]; n++)
        if (url[n] == '\\') url[n] = '/';
    return SDL_OpenURL(url);
}

void win_drawable_size(int *w, int *h) { SDL_GetWindowSizeInPixels(window, w, h); }

win_glproc win_gl_proc(const char *name) { return (win_glproc)SDL_GL_GetProcAddress(name); }
