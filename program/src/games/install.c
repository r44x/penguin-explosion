#include "games/install.h"

#include "core/config.h"
#include "core/log.h"
#include "core/paths.h"
#include "core/fs.h"
#include "nx/meta.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool install_dir_for(const char *id, char *out, size_t cap)
{
    char game[64], base[PEN_PATH_MAX];
    const char *dash = strchr(id, '-');
    size_t n = dash ? (size_t)(dash - id) : 0;
    if (!dash || !n || n >= sizeof game || !dash[1] || cap < PEN_PATH_MAX || strchr(id, '/') || strchr(id, '\\'))
        return false;
    memcpy(game, id, n);
    game[n] = 0;
    return fs_join(base, paths_built_dir(), game) && fs_join(out, base, dash + 1);
}

typedef struct {
    install_progress cb;
    void *user;
    uint64_t done, total;
    volatile bool *cancel;
} copy_ctx;

/* Copies a storage into path (through path.part, renamed when complete). */
static bool copy_out(storage *s, const char *path, copy_ctx *c, char *msg, size_t cap)
{
    enum { CHUNK = 4 << 20 };
    char part[PEN_PATH_MAX + 8];
    FILE *f;
    uint8_t *buf = malloc(CHUNK);
    uint64_t off = 0;
    bool ok;
    snprintf(part, sizeof part, "%s.part", path);
    f = fs_open(part, "wb");
    ok = f && buf;
    if (!ok) snprintf(msg, cap, "Can't write %s.", part);
    while (ok && off < s->size) {
        size_t k = s->size - off < CHUNK ? (size_t)(s->size - off) : CHUNK;
        if (c->cancel && *c->cancel) {
            snprintf(msg, cap, "It was cancelled.");
            ok = false;
            break;
        }
        if (!storage_read(s, off, buf, k)) {
            snprintf(msg, cap, "The dump can't be read at 0x%" PRIX64 ". It may be damaged.", off);
            ok = false;
        } else if (fwrite(buf, 1, k, f) != k) {
            snprintf(msg, cap, "Can't write %s. The disk may be full.", part);
            ok = false;
        }
        off += k;
        c->done += k;
        if (c->cb) c->cb(c->done, c->total, c->user);
    }
    free(buf);
    if (f && fclose(f) != 0 && ok) {
        snprintf(msg, cap, "Can't write %s. The disk may be full.", part);
        ok = false;
    }
    if (ok && !fs_rename(part, path)) {
        snprintf(msg, cap, "Can't rename %s.", part);
        ok = false;
    }
    if (!ok) fs_remove(part);
    return ok;
}

static bool write_bytes(const char *path, const void *data, size_t n)
{
    FILE *f = fs_open(path, "wb");
    bool ok = f && fwrite(data, 1, n, f) == n;
    if (f && fclose(f) != 0) ok = false;
    return ok;
}

bool install_game(library *lib, const lib_game *g, install_progress progress, void *user, volatile bool *cancel,
                  char *msg, size_t cap)
{
    char id[64], dir[PEN_PATH_MAX], path[PEN_PATH_MAX], v[64];
    game_handle h;
    storage *exefs = NULL, *romfs = NULL;
    copy_ctx c = {progress, user, 0, 0, cancel};
    config ini;
    uint8_t *data;
    size_t size;
    bool ok = false;

    library_game_id(g, id, sizeof id);
    if (g->problem[0]) {
        snprintf(msg, cap, "%s", g->problem);
        return false;
    }
    if (!install_dir_for(id, dir, sizeof dir) || !fs_mkdirs(dir)) {
        snprintf(msg, cap, "Can't create the game's folder for %s.", id);
        return false;
    }
    /* an older install of this version stops counting until the new one is complete */
    if (fs_join(path, dir, "install.ini")) fs_remove(path);
    if (!library_open_game(lib, g, &h, msg, cap))
        return false;
    if (!(exefs = game_exefs(&h, msg, cap)) || !(romfs = game_romfs(&h, msg, cap)))
        goto out;
    c.total = exefs->size + romfs->size;
    LOGI(SUB_FILES, "installing %s into %s (%" PRIu64 " MB)", id, dir, c.total >> 20);
    if (!fs_join(path, dir, "exefs.pfs0") || !copy_out(exefs, path, &c, msg, cap)) goto out;
    if (!fs_join(path, dir, "romfs.bin") || !copy_out(romfs, path, &c, msg, cap)) goto out;
    if (library_read_control(lib, g, "/control.nacp", &data, &size)) {
        if (fs_join(path, dir, "control.nacp")) write_bytes(path, data, size);
        free(data);
    }
    if (library_read_icon(lib, g, &data, &size)) {
        if (fs_join(path, dir, "icon.jpg")) write_bytes(path, data, size);
        free(data);
    }
    config_init(&ini);
    config_set(&ini, "id", id);
    snprintf(v, sizeof v, "%016" PRIX64, g->app_id);
    config_set(&ini, "title_id", v);
    snprintf(v, sizeof v, "%u", g->version);
    config_set(&ini, "version", v);
    config_set(&ini, "display_version", g->build ? g->build->display : g->display_version);
    config_set(&ini, "name", g->name);
    library_game_format(lib, g, v, sizeof v);
    config_set(&ini, "format", v);
    config_set(&ini, "build_id", g->build_id);
    snprintf(v, sizeof v, "%" PRIu64, exefs->size);
    config_set(&ini, "exefs_size", v);
    snprintf(v, sizeof v, "%" PRIu64, romfs->size);
    config_set(&ini, "romfs_size", v);
    if (!fs_join(path, dir, "install.ini") || !config_save(&ini, path)) {
        snprintf(msg, cap, "Can't write %s.", path);
        goto out;
    }
    LOGI(SUB_FILES, "installed %s", id);
    ok = true;
out:
    if (!ok) LOGW(SUB_FILES, "installing %s failed: %s", id, msg);
    storage_close(romfs);
    storage_close(exefs);
    game_close(&h);
    return ok;
}

/* Reads <dir>/install.ini; true when it describes a complete install. */
static bool load_install(const char *dir, installed_game *out)
{
    char path[PEN_PATH_MAX];
    config ini;
    const char *id;
    config_init(&ini);
    if (!fs_join(path, dir, "install.ini") || !fs_is_file(path) || !config_load(&ini, path))
        return false;
    id = config_get(&ini, "id", "");
    memset(out, 0, sizeof *out);
    snprintf(out->id, sizeof out->id, "%s", id);
    snprintf(out->dir, sizeof out->dir, "%s", dir);
    snprintf(out->name, sizeof out->name, "%s", config_get(&ini, "name", ""));
    snprintf(out->display_version, sizeof out->display_version, "%s", config_get(&ini, "display_version", ""));
    snprintf(out->format, sizeof out->format, "%s", config_get(&ini, "format", ""));
    snprintf(out->build_id, sizeof out->build_id, "%s", config_get(&ini, "build_id", ""));
    out->title_id = strtoull(config_get(&ini, "title_id", "0"), NULL, 16);
    out->version = (uint32_t)strtoul(config_get(&ini, "version", "0"), NULL, 10);
    /* both images there, at the sizes written */
    if (!id[0] || !fs_join(path, dir, "exefs.pfs0") ||
        fs_size(path) != (int64_t)strtoull(config_get(&ini, "exefs_size", "0"), NULL, 10) ||
        !fs_join(path, dir, "romfs.bin") ||
        fs_size(path) != (int64_t)strtoull(config_get(&ini, "romfs_size", "0"), NULL, 10))
        return false;
    return true;
}

typedef struct {
    installed_game *out;
    int max, n;
    char game_dir[PEN_PATH_MAX];
} list_ctx;

static bool version_cb(const char *name, bool is_dir, void *user)
{
    list_ctx *l = user;
    char dir[PEN_PATH_MAX];
    if (is_dir && l->n < l->max && fs_join(dir, l->game_dir, name) && load_install(dir, &l->out[l->n]))
        l->n++;
    return true;
}

static bool game_cb(const char *name, bool is_dir, void *user)
{
    list_ctx *l = user;
    if (is_dir && strncmp(name, "prinny", 6) == 0 && fs_join(l->game_dir, paths_built_dir(), name))
        fs_list_dir(l->game_dir, version_cb, l);
    return true;
}

int install_list(installed_game *out, int max)
{
    list_ctx l = {out, max, 0, ""};
    fs_list_dir(paths_built_dir(), game_cb, &l);
    return l.n;
}

bool install_find(const char *id, installed_game *out)
{
    char dir[PEN_PATH_MAX];
    return install_dir_for(id, dir, sizeof dir) && load_install(dir, out) && strcmp(out->id, id) == 0;
}

static storage *open_part(const installed_game *g, const char *name)
{
    char path[PEN_PATH_MAX];
    return fs_join(path, g->dir, name) ? storage_open_file(path) : NULL;
}

storage *install_exefs(const installed_game *g) { return open_part(g, "exefs.pfs0"); }
storage *install_romfs(const installed_game *g) { return open_part(g, "romfs.bin"); }

uint32_t install_languages(const installed_game *g)
{
    char path[PEN_PATH_MAX];
    uint8_t *d;
    long n;
    uint32_t langs = 0;
    nacp *nc;
    FILE *f;
    if (!fs_join(path, g->dir, "control.nacp") || !(f = fopen(path, "rb"))) return 0;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    d = n > 0 && n <= 0x10000 ? malloc((size_t)n) : NULL;
    nc = calloc(1, sizeof *nc);
    if (d && nc && fread(d, 1, (size_t)n, f) == (size_t)n && nacp_parse(nc, d, (size_t)n)) langs = nc->supported_languages;
    fclose(f);
    free(d);
    free(nc);
    return langs;
}
