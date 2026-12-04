/* Controller state from the host (SDL) into hid's shared memory, as player 1's Pro Controller. */
#ifndef PEN_HOS_HID_INPUT_H
#define PEN_HOS_HID_INPUT_H

#include <stdint.h>

/* Button bits as the Switch reports them (HidNpadButton, public). */
enum {
    PAD_A = 1u << 0, PAD_B = 1u << 1, PAD_X = 1u << 2, PAD_Y = 1u << 3,
    PAD_STICK_L = 1u << 4, PAD_STICK_R = 1u << 5, PAD_L = 1u << 6, PAD_R = 1u << 7,
    PAD_ZL = 1u << 8, PAD_ZR = 1u << 9, PAD_PLUS = 1u << 10, PAD_MINUS = 1u << 11,
    PAD_LEFT = 1u << 12, PAD_UP = 1u << 13, PAD_RIGHT = 1u << 14, PAD_DOWN = 1u << 15,
    PAD_LSTICK_LEFT = 1u << 16, PAD_LSTICK_UP = 1u << 17, PAD_LSTICK_RIGHT = 1u << 18, PAD_LSTICK_DOWN = 1u << 19,
    PAD_RSTICK_LEFT = 1u << 20, PAD_RSTICK_UP = 1u << 21, PAD_RSTICK_RIGHT = 1u << 22, PAD_RSTICK_DOWN = 1u << 23
};

typedef struct {
    uint64_t buttons;
    int32_t lx, ly, rx, ry;   /* -32767..32767, up is positive */
} pad_state;

/* Called often from the host's main loop: a new sample goes into the shared memory at most every
   4 ms (the console samples about that often). The stick-direction bits are derived here. */
void hid_input(const pad_state *p);

/* Deterministic mode: the buttons come from a script, one sample per presented frame, written as the
   game presents (a point in its own progress); hid_input is then ignored. frame: frames presented
   so far, as renderer_frames counts them. */
typedef uint64_t (*hid_script_fn)(unsigned frame);
void hid_set_script(hid_script_fn fn);
void hid_frame_presented(unsigned frame);

#endif
