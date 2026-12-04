/* The Button Style: which label each style shows, and finding prompt shapes in hand-built sheets (no
   game data: the games' own labels are recognised by hashes, so a made-up label is left alone). */
#include "test.h"

#include "gpu/buttons.h"

#include <stdint.h>

/* A 15x13 circle prompt at (x0, y0): outline 3, body 4, a made-up label in index 2. */
static void circle(uint8_t *s, int w, int x0, int y0)
{
    static const int first[13] = {5, 3, 2, 1, 1, 0, 0, 0, 1, 1, 2, 3, 5};
    for (int y = 0; y < 13; y++)
        for (int x = first[y]; x <= 14 - first[y]; x++) {
            bool edge = x == first[y] || x == 14 - first[y] || y == 0 || y == 12;
            s[(y0 + y) * w + x0 + x] = edge ? 3 : (x == 7 && y > 2 && y < 10) ? 2 : 4;
        }
}

/* An 18x18 disc prompt at (x0, y0): rim 3, body 1, a made-up mark in index 6 with a soft edge 4. */
static void disc(uint8_t *s, int w, int x0, int y0)
{
    static const int first[18] = {6, 4, 3, 2, 1, 1, 0, 0, 0, 0, 0, 0, 1, 1, 2, 3, 4, 6};
    for (int y = 0; y < 18; y++)
        for (int x = first[y]; x <= 17 - first[y]; x++) {
            bool rim = x == first[y] || x == 17 - first[y];
            s[(y0 + y) * w + x0 + x] = rim ? 3 : (x == 9 && y > 4 && y < 13) ? 6 : (x == 8 && y > 4 && y < 13) ? 4 : 1;
        }
}

int main(void)
{
    static uint8_t sheet[64 * 32];
    uint8_t before[sizeof sheet];

    /* labels: Switch shows the game's own; Xbox swaps A/B and X/Y by position only, and always renames
       the shoulders; PlayStation by position puts the circle where a Switch has A */
    CHECK(buttons_label(BUTTONS_SWITCH, BTN_A) == NULL);
    CHECK_STR(buttons_label(BUTTONS_XBOX, BTN_A), "B");
    CHECK_STR(buttons_label(BUTTONS_XBOX, BTN_Y), "X");
    CHECK_STR(buttons_label(BUTTONS_XBOX, BTN_B), "A");
    CHECK_STR(buttons_label(BUTTONS_XBOX, BTN_ZL), "LT");
    CHECK_STR(buttons_label(BUTTONS_XBOX, BTN_R), "RB");
    CHECK_STR(buttons_label(BUTTONS_PLAYSTATION, BTN_A), "circle");
    CHECK_STR(buttons_label(BUTTONS_PLAYSTATION, BTN_B), "cross");
    CHECK_STR(buttons_label(BUTTONS_PLAYSTATION, BTN_X), "triangle");
    CHECK_STR(buttons_label(BUTTONS_PLAYSTATION, BTN_Y), "square");
    CHECK_STR(buttons_label(BUTTONS_PLAYSTATION, BTN_L), "L1");
    CHECK(buttons_label(BUTTONS_PLAYSTATION, BTN_ZR) == NULL);   /* "R2" already */
    CHECK(buttons_label(BUTTONS_XBOX, BTN_COUNT) == NULL);

    /* shapes: two circles and an 18x12 frame are found; touching pixels make it no prompt */
    circle(sheet, 64, 1, 1);
    circle(sheet, 64, 20, 2);
    for (int y = 16; y < 28; y++)
        for (int x = 40; x < 58; x++) sheet[y * 64 + x] = (y == 16 || y == 27 || x == 40 || x == 57) ? 3 : 1;
    CHECK(buttons_count_shapes(sheet, 64, 32, 64) == 3);
    sheet[28 * 64 + 45] = 5;   /* a pixel under the frame */
    CHECK(buttons_count_shapes(sheet, 64, 32, 64) == 2);
    sheet[(1 + 6) * 64 + 1 + 7] = 0;   /* index 0 well inside a circle (a letter may use it): still one */
    CHECK(buttons_count_shapes(sheet, 64, 32, 64) == 2);
    sheet[(1 + 6) * 64 + 1 + 0] = 0;   /* a gap in its edge: no longer */
    CHECK(buttons_count_shapes(sheet, 64, 32, 64) == 1);

    /* patching: nothing while Switch is chosen; unknown labels stay as they are */
    memcpy(before, sheet, sizeof sheet);
    buttons_set_style(BUTTONS_SWITCH);
    CHECK(!buttons_active() && buttons_patch(sheet, 64, 32, 64) == 0);
    buttons_set_style(BUTTONS_PLAYSTATION);
    CHECK(buttons_active() && buttons_patch(sheet, 64, 32, 64) == 0);
    CHECK(memcmp(before, sheet, sizeof sheet) == 0);
    /* the 18x18 disc of text prompts: found; an unknown mark stays */
    memset(sheet, 0, sizeof sheet);
    disc(sheet, 64, 2, 2);
    disc(sheet, 64, 30, 10);
    CHECK(buttons_count_shapes(sheet, 64, 32, 64) == 2);
    memcpy(before, sheet, sizeof sheet);
    CHECK(buttons_patch(sheet, 64, 32, 64) == 0 && memcmp(before, sheet, sizeof sheet) == 0);
    buttons_set_style(99);   /* out of range: the game's own */
    CHECK(!buttons_active());
    TEST_DONE();
}
