/* ovh_present: the overlay through the template window's SDL renderer. A program that draws its own
   frames (OpenGL) leaves this file out and draws ovh_compose's layer itself. */
#include "platform/overlay_host.h"

#include "platform/window.h"

#include <string.h>

void ovh_present(const uint8_t *game_rgba, int w, int h, bool smooth)
{
    int pw = 0, ph = 0;
    win_frame f;
    ovh_layer l;
    memset(&f, 0, sizeof f);
    f.rgba = game_rgba;
    f.w = w;
    f.h = h;
    f.smooth = smooth;
    win_pixel_size(&pw, &ph);
    if (ovh_compose(pw, ph, &l)) {
        f.dim_r = l.dim_r;
        f.dim_g = l.dim_g;
        f.dim_b = l.dim_b;
        f.dim_a = l.dim_a;
        f.layer = l.layer;
        f.lx = l.x;
        f.ly = l.y;
        f.lw = l.w;
        f.lh = l.h;
        f.layer_changed = l.changed;
    }
    win_present_frame(&f);
}
