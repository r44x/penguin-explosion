/* A page of choices a game shows through the web applet (hos/web_choices.h: Prinny 1's save slots),
   drawn in the game window in the in-game menu's look. Logic and drawing only (no SDL): the window
   feeds it the menu's inputs (OV_UP ... from launcher/overlay.h) and sends back the answer. */
#ifndef PEN_LAUNCHER_CHOICE_PAGE_H
#define PEN_LAUNCHER_CHOICE_PAGE_H

#include "hos/web_choices.h"
#include "launcher/ui_canvas.h"

#include <stdbool.h>

/* What choice_page_input returns besides a choice (0..count-1). */
enum { CHOICE_NONE = -2, CHOICE_CLOSED = -1 };

typedef struct {
    web_choices c;
    int sel;
    float scroll;             /* how far the list is scrolled, so the chosen card stays in view */
    bool pad_mode;            /* shortcuts as the gamepad's buttons (filled by the caller) */
    char pad_ok[16], pad_back[16];
} choice_page;

void choice_page_open(choice_page *p, const web_choices *c);
int choice_page_input(choice_page *p, int input);
/* Draws on a canvas of OVERLAY_W x OVERLAY_H. */
void choice_page_draw(const choice_page *p, canvas *c);

#endif
