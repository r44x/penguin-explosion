/* Screenshots of the overlay without a window (penguin --cli overlay-shot, penguin-overlay-demo --shot):
   one state (tab, player, focused row, confirmation, prompt family) at one size, saved as PNG. The
   host answers with fixed values (a fixture), so the pictures are the same on every machine. */
#ifndef PEN_PLATFORM_OVERLAY_SHOT_H
#define PEN_PLATFORM_OVERLAY_SHOT_H

#include <stddef.h>

typedef struct {
    /* runtime texts and lists: "source=value" and "source=label|value;label|value;..." */
    const char *const *texts;
    const char *const *lists;
    /* controllers offered as input devices: "name|family" (family as in the ini: xbox ...) */
    const char *const *pads;
} ovs_fixture;

/* argv: the options after the command (penguin --cli overlay-shot --help lists them). Prints; returns
   the exit code. */
int ovs_run(const char *json, size_t len, const ovs_fixture *fx, int argc, char **argv);

#endif
