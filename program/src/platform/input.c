#include "platform/input.h"

#include <SDL3/SDL.h>
#include <stdio.h>
#include <string.h>

static SDL_Gamepad *pad;
static bool pad_used;   /* the last button or key pressed was the gamepad's (for the menu's shortcuts) */
static const uint64_t key_bits[INPUT_KEYS] = {PAD_UP, PAD_DOWN, PAD_LEFT, PAD_RIGHT, PAD_A, PAD_B, PAD_X, PAD_Y,
                                              PAD_L, PAD_R, PAD_ZL, PAD_ZR, PAD_PLUS, PAD_MINUS};
static int keys[INPUT_KEYS] = {SDL_SCANCODE_UP, SDL_SCANCODE_DOWN, SDL_SCANCODE_LEFT, SDL_SCANCODE_RIGHT, SDL_SCANCODE_X,
                               SDL_SCANCODE_Z, SDL_SCANCODE_S, SDL_SCANCODE_A, SDL_SCANCODE_Q, SDL_SCANCODE_W,
                               SDL_SCANCODE_1, SDL_SCANCODE_2, SDL_SCANCODE_RETURN, SDL_SCANCODE_BACKSPACE};

void input_default_keys(int out[INPUT_KEYS])
{
    static const int defaults[INPUT_KEYS] = {SDL_SCANCODE_UP, SDL_SCANCODE_DOWN, SDL_SCANCODE_LEFT, SDL_SCANCODE_RIGHT,
                                             SDL_SCANCODE_X, SDL_SCANCODE_Z, SDL_SCANCODE_S, SDL_SCANCODE_A, SDL_SCANCODE_Q,
                                             SDL_SCANCODE_W, SDL_SCANCODE_1, SDL_SCANCODE_2, SDL_SCANCODE_RETURN,
                                             SDL_SCANCODE_BACKSPACE};
    memcpy(out, defaults, sizeof defaults);
}

void input_configure(const int k[INPUT_KEYS])
{
    for (int i = 0; i < INPUT_KEYS; i++) keys[i] = k[i] > 0 && k[i] < SDL_SCANCODE_COUNT ? k[i] : 0;
}

void input_configure_names(const char *const names[INPUT_KEYS])
{
    int k[INPUT_KEYS];
    for (int i = 0; i < INPUT_KEYS; i++)
        k[i] = names[i] && names[i][0] ? (int)SDL_GetScancodeFromName(names[i]) : 0;
    input_configure(k);
}

/* A gamepad binding: a button, an axis past half way in one direction (triggers, stick directions),
   or nothing. */
typedef struct { int button, axis, sign; } pad_bind;

/* by position, as a Switch controller: the right face button is A, the bottom one B */
static pad_bind pad_binds[INPUT_KEYS] = {
    {SDL_GAMEPAD_BUTTON_DPAD_UP, -1, 0}, {SDL_GAMEPAD_BUTTON_DPAD_DOWN, -1, 0}, {SDL_GAMEPAD_BUTTON_DPAD_LEFT, -1, 0},
    {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, -1, 0}, {SDL_GAMEPAD_BUTTON_EAST, -1, 0}, {SDL_GAMEPAD_BUTTON_SOUTH, -1, 0},
    {SDL_GAMEPAD_BUTTON_NORTH, -1, 0}, {SDL_GAMEPAD_BUTTON_WEST, -1, 0}, {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, -1, 0},
    {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, -1, 0}, {-1, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 1}, {-1, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 1},
    {SDL_GAMEPAD_BUTTON_START, -1, 0}, {SDL_GAMEPAD_BUTTON_BACK, -1, 0},
};

static pad_bind pad_bind_named(const char *n)
{
    static const struct { const char *name; int button; } buttons[] = {
        {"south", SDL_GAMEPAD_BUTTON_SOUTH}, {"east", SDL_GAMEPAD_BUTTON_EAST}, {"west", SDL_GAMEPAD_BUTTON_WEST},
        {"north", SDL_GAMEPAD_BUTTON_NORTH}, {"back", SDL_GAMEPAD_BUTTON_BACK}, {"guide", SDL_GAMEPAD_BUTTON_GUIDE},
        {"start", SDL_GAMEPAD_BUTTON_START}, {"l3", SDL_GAMEPAD_BUTTON_LEFT_STICK}, {"r3", SDL_GAMEPAD_BUTTON_RIGHT_STICK},
        {"lb", SDL_GAMEPAD_BUTTON_LEFT_SHOULDER}, {"rb", SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER},
        {"dpad_up", SDL_GAMEPAD_BUTTON_DPAD_UP}, {"dpad_down", SDL_GAMEPAD_BUTTON_DPAD_DOWN},
        {"dpad_left", SDL_GAMEPAD_BUTTON_DPAD_LEFT}, {"dpad_right", SDL_GAMEPAD_BUTTON_DPAD_RIGHT},
    };
    static const struct { const char *name; int axis, sign; } axes[] = {
        {"lt", SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 1}, {"rt", SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 1},
        {"stick_l_up", SDL_GAMEPAD_AXIS_LEFTY, -1}, {"stick_l_down", SDL_GAMEPAD_AXIS_LEFTY, 1},
        {"stick_l_left", SDL_GAMEPAD_AXIS_LEFTX, -1}, {"stick_l_right", SDL_GAMEPAD_AXIS_LEFTX, 1},
        {"stick_r_up", SDL_GAMEPAD_AXIS_RIGHTY, -1}, {"stick_r_down", SDL_GAMEPAD_AXIS_RIGHTY, 1},
        {"stick_r_left", SDL_GAMEPAD_AXIS_RIGHTX, -1}, {"stick_r_right", SDL_GAMEPAD_AXIS_RIGHTX, 1},
    };
    pad_bind b = {-1, -1, 0};
    for (size_t i = 0; n && i < sizeof buttons / sizeof *buttons; i++)
        if (strcmp(n, buttons[i].name) == 0) b.button = buttons[i].button;
    for (size_t i = 0; n && i < sizeof axes / sizeof *axes; i++)
        if (strcmp(n, axes[i].name) == 0) { b.axis = axes[i].axis; b.sign = axes[i].sign; }
    return b;
}

/* the names A and B are bound to, for the pages' prompts ("east", "south" by default) */
static char pad_ok_name[24] = "east", pad_back_name[24] = "south";

void input_configure_pad(const char *const names[INPUT_KEYS])
{
    for (int i = 0; i < INPUT_KEYS; i++) pad_binds[i] = pad_bind_named(names[i]);
    snprintf(pad_ok_name, sizeof pad_ok_name, "%s", names[4] && names[4][0] ? names[4] : "east");
    snprintf(pad_back_name, sizeof pad_back_name, "%s", names[5] && names[5][0] ? names[5] : "south");
}

static void open_any(void)
{
    int n = 0;
    SDL_JoystickID *ids = SDL_GetGamepads(&n);
    for (int i = 0; ids && i < n && !pad; i++)
        pad = SDL_OpenGamepad(ids[i]);
    SDL_free(ids);
}

void input_event(const void *sdl_event)
{
    const SDL_Event *e = sdl_event;
    if (e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) pad_used = true;
    else if (e->type == SDL_EVENT_KEY_DOWN || e->type == SDL_EVENT_MOUSE_BUTTON_DOWN) pad_used = false;
    else if (e->type == SDL_EVENT_MOUSE_MOTION && SDL_fabsf(e->motion.xrel) + SDL_fabsf(e->motion.yrel) > 4) pad_used = false;
    if (e->type == SDL_EVENT_GAMEPAD_ADDED && !pad) {
        pad = SDL_OpenGamepad(e->gdevice.which);
    } else if (e->type == SDL_EVENT_GAMEPAD_REMOVED && pad && SDL_GetGamepadID(pad) == e->gdevice.which) {
        SDL_CloseGamepad(pad);
        pad = NULL;
        open_any();
    }
}

static int32_t axis(SDL_GamepadAxis a, bool flip)
{
    int32_t v = SDL_GetGamepadAxis(pad, a);
    if (v < -32767) v = -32767;
    if (flip) v = -v;   /* SDL's sticks point down for positive y; the Switch's point up */
    return v > -4000 && v < 4000 ? 0 : v;   /* a small dead zone */
}

void input_read(pad_state *out)
{
    const bool *kb = SDL_GetKeyboardState(NULL);
    *out = (pad_state){0};
    if (pad) {
        for (int i = 0; i < INPUT_KEYS; i++) {   /* the bindings: by position by default, as on a Switch controller */
            const pad_bind *b = &pad_binds[i];
            bool down = b->button >= 0 ? SDL_GetGamepadButton(pad, (SDL_GamepadButton)b->button)
                      : b->axis >= 0 ? (int)SDL_GetGamepadAxis(pad, (SDL_GamepadAxis)b->axis) * b->sign > 16384 : false;
            if (down) out->buttons |= key_bits[i];
        }
        if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_LEFT_STICK)) out->buttons |= PAD_STICK_L;
        if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_RIGHT_STICK)) out->buttons |= PAD_STICK_R;
        out->lx = axis(SDL_GAMEPAD_AXIS_LEFTX, false);
        out->ly = axis(SDL_GAMEPAD_AXIS_LEFTY, true);
        out->rx = axis(SDL_GAMEPAD_AXIS_RIGHTX, false);
        out->ry = axis(SDL_GAMEPAD_AXIS_RIGHTY, true);
    }
    for (int i = 0; kb && i < INPUT_KEYS; i++)
        if (keys[i] > 0 && kb[keys[i]]) out->buttons |= key_bits[i];
}

bool input_pad_used(void) { return pad && pad_used; }

void input_pad_buttons(const char **ok, const char **back)
{
    *ok = pad_ok_name;
    *back = pad_back_name;
}

/* ---- development: a virtual SDL gamepad (PEN_PAD_SCRIPT) ----
   Its presses go through SDL's own gamepad path, as a real controller's do, so a run nobody watches can
   still check what the controller does on a page. Button i is SDL_GamepadButton i (every button is
   declared, so SDL numbers them in that order). */
static SDL_Joystick *vjoy;

bool input_virtual_attach(void)
{
    SDL_VirtualJoystickDesc desc;
    SDL_JoystickID id;
    /* a run nobody watches has no focused window, and SDL drops controller input without focus */
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    desc.name = "penguin virtual gamepad";
    if (!(id = SDL_AttachVirtualJoystick(&desc)) || !(vjoy = SDL_OpenJoystick(id)))
        return false;
    if (pad) SDL_CloseGamepad(pad);
    pad = SDL_OpenGamepad(id);   /* this one, even if a real controller is plugged in */
    return pad != NULL;
}

void input_virtual_script(const char *script, int page, uint64_t ms)
{
    bool down[SDL_GAMEPAD_BUTTON_COUNT] = {0};
    const char *s = script;
    if (!vjoy) return;
    while (s && *s) {   /* "<page>/<ms>:<button>,...": each press held 120 ms */
        int pg = 0, used = 0;
        unsigned at = 0;
        char name[24];
        SDL_GamepadButton b;
        if (sscanf(s, "%d/%u:%23[^,]%n", &pg, &at, name, &used) != 3) break;
        b = SDL_GetGamepadButtonFromString(name);
        if (pg == page && b > SDL_GAMEPAD_BUTTON_INVALID && b < SDL_GAMEPAD_BUTTON_COUNT && ms >= at && ms < at + 120u)
            down[b] = true;
        s += used;
        if (*s == ',') s++;
    }
    for (int i = 0; i < SDL_GAMEPAD_BUTTON_COUNT; i++)
        SDL_SetJoystickVirtualButton(vjoy, i, down[i]);
}

bool input_virtual_active(void) { return vjoy != NULL; }

void input_close(void)
{
    if (pad) SDL_CloseGamepad(pad);
    pad = NULL;
    if (vjoy) SDL_CloseJoystick(vjoy);
    vjoy = NULL;
}
