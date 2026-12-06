/* A page of choices a game shows through the web applet (hos/web_choices.h: the Prinny games' save
   slots), drawn in the game window in the in-game overlay's look (the Penpot board "Save Slots /
   Prinny 1 / Keyboard"): its 850 x 594 panel and header, a card per entry, its footer hints. Logic and
   drawing only (no SDL): the window feeds it inputs (CHOICE_UP ...) and the mouse, draws it as a layer over the
   game (choice_page_layer, as the overlay's) and sends back the answer. */
#ifndef PEN_LAUNCHER_CHOICE_PAGE_H
#define PEN_LAUNCHER_CHOICE_PAGE_H

#include "hos/web_choices.h"
#include "ui/overlay.h"
#include "ui/ui_canvas.h"

#include <stdbool.h>

/* choice_page_input's inputs */
enum { CHOICE_UP, CHOICE_DOWN, CHOICE_OK, CHOICE_BACK };

/* What choice_page_input returns besides a choice (0..count-1). */
enum { CHOICE_NONE = -2, CHOICE_CLOSED = -1 };

typedef struct {
    web_choices c;
    int sel;
    float scroll;             /* how far the list is scrolled (design units), so the chosen card stays in view */
    /* filled by the caller */
    char initials[8], game[128], title[96];   /* the header: the overlay's own */
    int family;               /* the prompts shown (UIP_FAMILY_*) */
    int pad_ok, pad_back;     /* the controller's buttons that choose and go back (UIP_PAD_*) */
    bool hover_close;         /* the mouse is over the close button */
    bool dirty;               /* drawn again only when something changed */
} choice_page;

void choice_page_open(choice_page *p, const web_choices *c);
int choice_page_input(choice_page *p, int input);
/* The mouse, in the pixels of a window of win_w x win_h: over a card it focuses it, a click chooses it
   (or goes back, on the close button), the wheel scrolls (steps, up > 0). Returns as choice_page_input. */
int choice_page_mouse(choice_page *p, int win_w, int win_h, float x, float y, bool moved, bool clicked, float wheel);

/* The page as layers over a window of win_w x win_h, as the overlay's: a dim over the whole window,
   then the panel at x, y, w, h, which choice_page_draw draws on a transparent canvas of that size. */
void choice_page_layer(int win_w, int win_h, ov_layer *l);
void choice_page_draw(choice_page *p, canvas *c, int win_w, int win_h);

#endif
