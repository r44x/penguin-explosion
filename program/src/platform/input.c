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
    static const struct { SDL_GamepadButton b; uint64_t bit; } buttons[] = {
        {SDL_GAMEPAD_BUTTON_SOUTH, PAD_B}, {SDL_GAMEPAD_BUTTON_EAST, PAD_A},
        {SDL_GAMEPAD_BUTTON_WEST, PAD_Y}, {SDL_GAMEPAD_BUTTON_NORTH, PAD_X},   /* the face buttons come first */
        {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, PAD_L}, {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, PAD_R},
        {SDL_GAMEPAD_BUTTON_LEFT_STICK, PAD_STICK_L}, {SDL_GAMEPAD_BUTTON_RIGHT_STICK, PAD_STICK_R},
        {SDL_GAMEPAD_BUTTON_START, PAD_PLUS}, {SDL_GAMEPAD_BUTTON_BACK, PAD_MINUS},
        {SDL_GAMEPAD_BUTTON_DPAD_LEFT, PAD_LEFT}, {SDL_GAMEPAD_BUTTON_DPAD_UP, PAD_UP},
        {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, PAD_RIGHT}, {SDL_GAMEPAD_BUTTON_DPAD_DOWN, PAD_DOWN},
    };
    const bool *kb = SDL_GetKeyboardState(NULL);
    *out = (pad_state){0};
    if (pad) {
        for (size_t i = 0; i < sizeof buttons / sizeof *buttons; i++)   /* by position, as on a Switch controller */
            if (SDL_GetGamepadButton(pad, buttons[i].b)) out->buttons |= buttons[i].bit;
        if (SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 16384) out->buttons |= PAD_ZL;
        if (SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 16384) out->buttons |= PAD_ZR;
        out->lx = axis(SDL_GAMEPAD_AXIS_LEFTX, false);
        out->ly = axis(SDL_GAMEPAD_AXIS_LEFTY, true);
        out->rx = axis(SDL_GAMEPAD_AXIS_RIGHTX, false);
        out->ry = axis(SDL_GAMEPAD_AXIS_RIGHTY, true);
    }
    for (int i = 0; kb && i < INPUT_KEYS; i++)
        if (keys[i] > 0 && kb[keys[i]]) out->buttons |= key_bits[i];
}

bool input_pad_used(void) { return pad && pad_used; }

static const char *label_name(SDL_GamepadButtonLabel l)
{
    switch (l) {
    case SDL_GAMEPAD_BUTTON_LABEL_A: return "A";
    case SDL_GAMEPAD_BUTTON_LABEL_B: return "B";
    case SDL_GAMEPAD_BUTTON_LABEL_X: return "X";
    case SDL_GAMEPAD_BUTTON_LABEL_Y: return "Y";
    case SDL_GAMEPAD_BUTTON_LABEL_CROSS: return "Cross";
    case SDL_GAMEPAD_BUTTON_LABEL_CIRCLE: return "Circle";
    case SDL_GAMEPAD_BUTTON_LABEL_SQUARE: return "Square";
    case SDL_GAMEPAD_BUTTON_LABEL_TRIANGLE: return "Triangle";
    default: return "?";
    }
}

void input_pad_names(char *ok, char *back, char *pages, size_t cap)
{
    /* the buttons that act as the Switch's A (right) and B (bottom), by what's printed on them */
    SDL_GamepadButton a = SDL_GAMEPAD_BUTTON_EAST, b = SDL_GAMEPAD_BUTTON_SOUTH;
    SDL_GamepadType t = pad ? SDL_GetGamepadType(pad) : SDL_GAMEPAD_TYPE_UNKNOWN;
    snprintf(ok, cap, "%s", pad ? label_name(SDL_GetGamepadButtonLabel(pad, a)) : "A");
    snprintf(back, cap, "%s", pad ? label_name(SDL_GetGamepadButtonLabel(pad, b)) : "B");
    snprintf(pages, cap, "%s", t == SDL_GAMEPAD_TYPE_XBOX360 || t == SDL_GAMEPAD_TYPE_XBOXONE ? "LB/RB"
                             : t == SDL_GAMEPAD_TYPE_PS3 || t == SDL_GAMEPAD_TYPE_PS4 || t == SDL_GAMEPAD_TYPE_PS5 ? "L1/R1" : "L/R");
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
