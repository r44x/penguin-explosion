/* The provider in use, and the cached picture's place (launcher_provider.h). */
#include "launcher/launcher_provider.h"

#include "core/log.h"
#include "core/paths.h"
#include "ui/ui_image.h"

#include <stdio.h>
#include <stdlib.h>

const launcher_provider *launcher_provider_active(void)
{
    const char *demo = getenv("PEN_LAUNCHER_DEMO");
    if (demo && demo[0]) {
        const launcher_provider *p = launcher_demo(demo);
        if (p) return p;
        LOGW(SUB_LAUNCHER, "PEN_LAUNCHER_DEMO=%s: no such demo (switch, psp, saturn, recompiling)", demo);
    }
    return launcher_project();
}

void launcher_picture_path(const char *id, char *out, size_t cap)
{
    char dir[PEN_PATH_MAX], path[PEN_PATH_MAX];
    if (!fs_join(dir, paths_built_dir(), id) || !fs_join(path, dir, "picture.bmp")) {
        if (cap) out[0] = 0;
        return;
    }
    snprintf(out, cap, "%s", path);
}

bool launcher_save_picture(const char *id, const uint8_t *rgba, int w, int h)
{
    char dir[PEN_PATH_MAX], path[PEN_PATH_MAX];
    launcher_picture_path(id, path, sizeof path);
    if (!path[0] || !fs_dirname(dir, path) || !fs_mkdirs(dir) || !ui_image_save_bmp(path, rgba, w, h)) {
        LOGW(SUB_LAUNCHER, "%s: could not save the launcher's picture (the launcher draws a tile instead)", id);
        return false;
    }
    LOGI(SUB_LAUNCHER, "%s: picture saved (%dx%d)", id, w, h);
    return true;
}
