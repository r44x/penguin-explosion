/* penguin --cli: scan, identify, keys, extract, nso. */
#include "launcher/launcher.h"
#include "core/config.h"
#include "core/fs.h"
#include "core/log.h"
#include "core/paths.h"
#include "core/proc.h"
#include "core/thread.h"
#include "crypto/aes.h"
#include "games/install.h"
#include "games/library.h"
#include "games/versions.h"
#include "recomp/recomp.h"
#include "launcher/choice_page.h"
#include "launcher/launcher_ui.h"
#include "launcher/settings.h"
#include "platform/overlay_host.h"
#include "ui/ui_prompts.h"
#include "ui/ui_text.h"
#include "nx/meta.h"
#include "games/vfs.h"
#include "gpu/buttons.h"
#include "gpu/maxwell.h"
#include "gpu/maxwell_glsl.h"
#include "hos/kernel.h"
#include "hos/memory.h"
#include "gpu/renderer.h"
#include "platform/input.h"
#include "platform/sound.h"
#include "platform/window.h"
#include "hos/audio_output.h"
#include "nx/nso.h"
#include "nx/romfs.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

extern const char pen_overlay_json[];   /* program/overlay.json, embedded by penguin-ovtool */
extern const size_t pen_overlay_json_len;

const char *launcher_config_path(void)
{
    static char path[PEN_PATH_MAX];
    if (!path[0] && !fs_join(path, paths_data_dir(), "penguin.ini"))
        path[0] = 0;
    return path;
}

static config *load_config(void)
{
    static config c;
    static bool loaded;
    if (!loaded) {
        config_init(&c);
        config_load(&c, launcher_config_path());
        loaded = true;
    }
    return &c;
}

uint32_t launcher_setting_languages(uint32_t nacp_languages)
{
    uint32_t m = 0;
    for (int i = 0; i < NACP_LANGUAGES; i++) {
        int l = nacp_language_setting(i);
        if ((nacp_languages >> i & 1) && l >= 0 && l < SETTINGS_LANGUAGES) m |= 1u << l;
    }
    return m;
}

int launcher_language(void)
{
    int lang = atoi(config_get(load_config(), "game_language", "1"));
    return lang >= 0 && lang < SETTINGS_LANGUAGES ? lang : 1;
}

void launcher_set_language(int lang)
{
    config *c = load_config();
    char v[16];
    snprintf(v, sizeof v, "%d", lang);
    config_set(c, "game_language", v);
    if (!config_save(c, launcher_config_path()))
        LOGW(SUB_LAUNCHER, "can't save the settings to %s", launcher_config_path());
}

void launcher_games_dir(const char *override, char *out, size_t cap)
{
    const char *set = config_get(load_config(), "games_dir", "");
    char def[PEN_PATH_MAX];
    if (override && *override)
        snprintf(out, cap, "%s", override);
    else if (*set)
        snprintf(out, cap, "%s", set);
    else if (paths_games_dir())
        snprintf(out, cap, "%s", paths_games_dir());
    else if (fs_join(def, paths_data_dir(), "games"))
        snprintf(out, cap, "%s", def);
    else
        snprintf(out, cap, ".");
}

/* A prod.keys named outright, and the title.keys beside it when there is one (as when found in a folder). */
static bool keys_load_beside(keys_set *k, const char *path, char *msg, size_t cap)
{
    char dir[PEN_PATH_MAX], tk[PEN_PATH_MAX];
    if (!keys_load(k, path, msg, cap)) return false;
    if (fs_dirname(dir, path) && fs_join(tk, dir, "title.keys") && fs_is_file(tk)) keys_load_titlekeys(k, tk);
    return true;
}

bool launcher_load_keys(keys_set *k, const char *explicit_path, const char *games_dir, char *msg, size_t cap)
{
    const char *set = config_get(load_config(), "keys_path", "");
    const char *dirs[2];
    keys_init(k);
    if (explicit_path && *explicit_path)
        return keys_load_beside(k, explicit_path, msg, cap);
    if (*set)
        return keys_load_beside(k, set, msg, cap);
    dirs[0] = games_dir;
    dirs[1] = paths_data_dir();
    return keys_find_and_load(k, dirs, 2, msg, cap);
}

/* ---- helpers ---------------------------------------------------------------------------- */

typedef struct {
    const char *keys;
    const char *games;
    const char *out;
    bool verbose;
    bool trace_svc;
    bool trace_ipc;
    bool dump;
    bool html;
    unsigned long long steps;
    const char *game_file[2], *update_file[2];   /* prepare: each game's dump and its update (RecompLauncher's inputs) */
    const char *title_keys;                      /* prepare: a title.keys picked on its own */
    int nargs;
    const char *args[8];
} cli_opts;

static bool parse_opts(int argc, char **argv, cli_opts *o)
{
    memset(o, 0, sizeof *o);
    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--keys") == 0 && i + 1 < argc) o->keys = argv[++i];
        else if (strncmp(argv[i], "--keys=", 7) == 0) o->keys = argv[i] + 7;
        else if (strncmp(argv[i], "--title-keys=", 13) == 0) o->title_keys = argv[i] + 13;
        else if (strncmp(argv[i], "--prinny1=", 10) == 0) o->game_file[0] = argv[i] + 10;
        else if (strncmp(argv[i], "--prinny2=", 10) == 0) o->game_file[1] = argv[i] + 10;
        else if (strncmp(argv[i], "--prinny1-update=", 17) == 0) o->update_file[0] = argv[i] + 17;
        else if (strncmp(argv[i], "--prinny2-update=", 17) == 0) o->update_file[1] = argv[i] + 17;
        else if (strcmp(argv[i], "--games") == 0 && i + 1 < argc) o->games = argv[++i];
        else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) o->out = argv[++i];
        else if (strcmp(argv[i], "--steps") == 0 && i + 1 < argc) o->steps = strtoull(argv[++i], NULL, 0);
        else if (strcmp(argv[i], "--trace-svc") == 0) o->trace_svc = true;
        else if (strcmp(argv[i], "--trace-ipc") == 0) o->trace_ipc = true;
        else if (strcmp(argv[i], "--dump") == 0) o->dump = true;
        else if (strcmp(argv[i], "--html") == 0) o->html = true;
        else if (strcmp(argv[i], "-v") == 0 || strcmp(argv[i], "--verbose") == 0) o->verbose = true;
        else if (argv[i][0] == '-' && argv[i][1] == '-') {
            fprintf(stderr, "unknown option %s\n", argv[i]);
            return false;
        } else if (o->nargs < 8) o->args[o->nargs++] = argv[i];
    }
    return true;
}

static keys_set *keys_or_die(const cli_opts *o, const char *games_dir)
{
    keys_set *k = malloc(sizeof *k);
    char msg[512];
    if (!k)
        return NULL;
    if (!launcher_load_keys(k, o->keys, games_dir, msg, sizeof msg)) {
        fprintf(stderr, "keys: %s\n", msg);
        free(k);
        return NULL;
    }
    return k;
}

static library *scan_library(const cli_opts *o, keys_set *k, const char *where, bool quiet)
{
    library *lib = library_new(k);
    int n;
    if (!lib)
        return NULL;
    n = library_add_path(lib, where);
    if (!quiet)
        printf("%d dump file(s) in %s\n", n, where);
    library_resolve(lib);
    (void)o;
    return lib;
}

static const char *support_text(const lib_game *g)
{
    if (!g->title) return "not a Prinny title";
    if (g->problem[0]) return g->problem;
    if (!g->build) return "unknown version";
    if (g->build->support == BUILD_TARGET) return "supported";
    if (g->build->support == BUILD_UNTESTED) return "supported, untested (no dump of it was ever run here): it may not work";
    return "update to 1.0.3 recommended (can be tried)";
}

static void print_game(const library *lib, const lib_game *g)
{
    char id[96];
    library_game_id(g, id, sizeof id);
    printf("  %-24s %s\n", id, g->title ? g->title->name : (g->name[0] ? g->name : "?"));
    printf("      %s, title %016llX, version v%u", g->title ? g->title->family : "?",
           (unsigned long long)g->app_id, g->version);
    if (g->display_version[0])
        printf(" (%s)", g->display_version);
    printf("\n");
    if (g->build_id[0])
        printf("      build %s%s\n", g->build_id, g->build_id_unexpected ? "  [differs from the known build!]" : "");
    printf("      from: %s", g->base >= 0 ? fs_basename(lib->files[lib->metas[g->base].file].path) : "(no base)");
    if (g->patch >= 0)
        printf(" + %s", fs_basename(lib->files[lib->metas[g->patch].file].path));
    printf("\n      status: %s\n", support_text(g));
}

/* ---- commands --------------------------------------------------------------------------- */

static int cmd_keys(const cli_opts *o)
{
    char games[PEN_PATH_MAX];
    keys_set *k;
    int kaek = 0, tkek = 0, top = -1;
    launcher_games_dir(o->games, games, sizeof games);
    k = keys_or_die(o, games);
    if (!k)
        return 1;
    for (int g = 0; g < KEYS_GENERATIONS; g++) {
        kaek += k->have_kaek[g];
        tkek += k->have_titlekek[g];
        if (k->have_kaek[g])
            top = g;
    }
    printf("keys: %s\n", k->path);
    printf("  header_key: %s\n", k->have_header_key ? "yes" : "MISSING");
    printf("  key_area_key_application: %d generation(s), newest %02x\n", kaek, top);
    printf("  titlekek: %d generation(s)\n", tkek);
    printf("  title keys: %d (title.keys)\n", k->titlekey_count);
    printf("  AES-NI: %s\n", aes_hw_available() ? "yes" : "no");
    free(k);
    return 0;
}

static int cmd_scan(const cli_opts *o)
{
    char games[PEN_PATH_MAX];
    keys_set *k;
    library *lib;
    int problems = 0, prinny = 0;

    launcher_games_dir(o->nargs > 0 ? o->args[0] : o->games, games, sizeof games);
    if (!fs_is_dir(games) && !fs_is_file(games)) {
        printf("no dumps found: %s doesn't exist\n", games);
        return 1;
    }
    k = keys_or_die(o, o->nargs > 0 && fs_is_dir(o->args[0]) ? o->args[0] : games);
    if (!k)
        return 1;
    lib = scan_library(o, k, games, false);
    if (!lib) {
        free(k);
        return 1;
    }
    if (lib->nfiles == 0)
        printf("no dumps found (looking for .nsp and .xci)\n");
    for (int i = 0; i < lib->nfiles; i++) {
        const lib_file *f = &lib->files[i];
        printf("%s %s\n", f->ok ? (f->c.kind == CONTAINER_XCI ? "[XCI]" : "[NSP]") : "[ ! ]", fs_basename(f->path));
        for (int m = 0; m < lib->nmetas; m++)
            if (lib->metas[m].file == i)
                printf("      %-12s %016llX v%u\n", cnmt_type_name(lib->metas[m].meta.type),
                       (unsigned long long)lib->metas[m].meta.title_id, lib->metas[m].meta.version);
        if (f->error[0]) {
            printf("      problem: %s\n", f->error);
            problems++;
        }
    }
    printf("\ngames:\n");
    for (int i = 0; i < lib->ngames; i++) {
        if (!lib->games[i].title)
            continue;
        print_game(lib, &lib->games[i]);
        prinny++;
    }
    if (!prinny)
        printf("  (none)\n");
    for (int i = 0; i < lib->ngames; i++)
        if (!lib->games[i].title)
            printf("  other title %016llX v%u: ignored\n", (unsigned long long)lib->games[i].app_id,
                   lib->games[i].version);
    library_free(lib);
    free(k);
    return problems ? 3 : 0;
}

static int cmd_identify(const cli_opts *o)
{
    char games[PEN_PATH_MAX], msg[256];
    keys_set *k;
    container c;
    if (o->nargs < 1) {
        fprintf(stderr, "usage: penguin --cli identify <file.nsp|file.xci>\n");
        return 2;
    }
    launcher_games_dir(o->games, games, sizeof games);
    if (!(k = keys_or_die(o, games)))
        return 1;
    if (!container_open(&c, o->args[0], msg, sizeof msg)) {
        printf("%s: %s\n", o->args[0], msg);
        free(k);
        return 1;
    }
    printf("%s: %s, %d entries\n", fs_basename(o->args[0]), c.kind == CONTAINER_XCI ? "XCI (secure partition)" : "NSP",
           c.entries.count);
    /* tickets first, so titlekey content can be opened */
    for (int i = 0; i < c.entries.count; i++) {
        const pfs_entry *e = &c.entries.entries[i];
        size_t n = strlen(e->name);
        if (n > 4 && strcmp(e->name + n - 4, ".tik") == 0 && e->size <= 0x1000) {
            uint8_t *d = storage_read_alloc(c.part, e->offset, (size_t)e->size);
            ticket t;
            if (d && ticket_parse(&t, d, (size_t)e->size) && !t.personalized)
                keys_add_titlekey(k, t.rights_id, t.titlekey);
            free(d);
        }
    }
    for (int i = 0; i < c.entries.count; i++) {
        const pfs_entry *e = &c.entries.entries[i];
        size_t n = strlen(e->name);
        printf("  %-44s %12llu", e->name, (unsigned long long)e->size);
        if (n > 4 && strcmp(e->name + n - 4, ".nca") == 0) {
            storage *raw = pfs_entry_storage(c.part, e);
            nca a;
            if (raw && nca_open(&a, raw, k, msg, sizeof msg)) {
                printf("  %-8s %016llX keygen %u %s%s\n", nca_content_type_name(a.content_type),
                       (unsigned long long)a.program_id, a.key_gen, a.has_rights ? "titlekey" : "key area",
                       a.have_key ? "" : "  [no key]");
                for (int s = 0; s < 4; s++) {
                    if (!a.sec[s].present)
                        continue;
                    printf("      section %d: %s, encryption %d, %llu bytes%s\n", s,
                           a.sec[s].fs_type == NCA_FS_ROMFS ? "RomFS" : "PFS0", a.sec[s].enc_type,
                           (unsigned long long)a.sec[s].size, a.sec[s].enc_type == NCA_ENC_BKTR ? " (update patch)" : "");
                    if (a.sec[s].fs_type == NCA_FS_PFS0 && a.have_key && o->verbose) {
                        storage *fs = nca_fs(&a, s);
                        pfs p;
                        if (fs && pfs_open(&p, fs, 0)) {
                            for (int j = 0; j < p.count; j++)
                                printf("          %-24s %llu\n", p.entries[j].name, (unsigned long long)p.entries[j].size);
                            pfs_free(&p);
                        }
                        storage_close(fs);
                    }
                }
                if (!a.have_key)
                    printf("      %s\n", a.key_problem);
                nca_close(&a);
            } else {
                printf("  %s\n", msg);
            }
            storage_close(raw);
        } else {
            printf("\n");
        }
    }
    container_close(&c);
    free(k);
    return 0;
}

/* Resolves the game argument: an id from 'scan', or the only/latest supported game when omitted. */
static const lib_game *pick_game(const library *lib, const char *id)
{
    const lib_game *g = id ? library_find_game(lib, id) : NULL;
    if (!g && id)
        fprintf(stderr, "no game '%s' (run 'penguin --cli scan' for the ids)\n", id);
    return g;
}

typedef struct {
    storage *rom;
    char root[PEN_PATH_MAX];
    uint64_t done, total, next_report;
    int files;
    bool failed;
    char err[PEN_PATH_MAX + 64];
} extract_ctx;

static bool count_cb(const char *path, uint64_t off, uint64_t size, void *user)
{
    extract_ctx *x = user;
    (void)path; (void)off;
    x->total += size;
    x->files++;
    return true;
}

static bool safe_rel(const char *p)
{
    /* RomFS names come from the dump: refuse anything that could leave the output folder */
    const char *s = p;
    while (*s) {
        const char *e = strchr(s, '/');
        size_t n = e ? (size_t)(e - s) : strlen(s);
        if ((n == 2 && s[0] == '.' && s[1] == '.') || memchr(s, '\\', n) || memchr(s, ':', n))
            return false;
        s += n;
        if (*s == '/')
            s++;
    }
    return true;
}

static bool extract_cb(const char *path, uint64_t off, uint64_t size, void *user)
{
    extract_ctx *x = user;
    char full[PEN_PATH_MAX], dir[PEN_PATH_MAX];
    if (!safe_rel(path + 1) || !fs_join(full, x->root, path + 1) || !fs_dirname(dir, full) || !fs_mkdirs(dir) ||
        !storage_save(x->rom, off, size, full)) {
        snprintf(x->err, sizeof x->err, "can't write %s", path);
        x->failed = true;
        return false;
    }
    x->done += size;
    if (x->done >= x->next_report) {
        printf("\r  romfs: %3d%%", x->total ? (int)(x->done * 100 / x->total) : 100);
        fflush(stdout);
        x->next_report += 64ull << 20;
    }
    return true;
}

static int cmd_extract(const cli_opts *o)
{
    char games[PEN_PATH_MAX], out[PEN_PATH_MAX], sub[PEN_PATH_MAX], id[96], msg[256];
    keys_set *k;
    library *lib;
    const lib_game *g;
    game_handle h;
    storage *exefs = NULL, *rom = NULL;
    int rc = 1;
    clock_t t0 = clock();

    if (o->nargs < 1) {
        fprintf(stderr, "usage: penguin --cli extract <game id> [--out <folder>] [--html]\n");
        return 2;
    }
    launcher_games_dir(o->games, games, sizeof games);
    if (!(k = keys_or_die(o, games)))
        return 1;
    if (!(lib = scan_library(o, k, games, true))) {
        free(k);
        return 1;
    }
    if (!(g = pick_game(lib, o->args[0])))
        goto done;
    if (g->problem[0]) {
        fprintf(stderr, "%s\n", g->problem);
        goto done;
    }
    library_game_id(g, id, sizeof id);
    if (o->out)
        snprintf(out, sizeof out, "%s", o->out);
    else if (!fs_join(out, paths_built_dir(), g->title->slug) || !fs_join(out, out, id + strlen(g->title->slug) + 1))
        goto done;
    printf("extracting %s%s to %s\n", id, o->html ? "'s HTML documents" : "", out);
    if (!library_open_content(lib, g, o->html ? CONTENT_HTML : CONTENT_PROGRAM, &h, msg, sizeof msg)) {
        fprintf(stderr, "%s\n", msg);
        goto done;
    }

    /* ExeFS: main, main.npdm, rtld, sdk, subsdk* (the HTML documents have none) */
    if (o->html) {
        /* nothing */
    } else if (!(exefs = game_exefs(&h, msg, sizeof msg))) {
        fprintf(stderr, "%s\n", msg);
        goto close;
    } else {
        pfs p;
        if (!pfs_open(&p, exefs, 0) || !fs_join(sub, out, "exefs") || !fs_mkdirs(sub)) {
            fprintf(stderr, "can't read the ExeFS\n");
            goto close;
        }
        for (int i = 0; i < p.count; i++) {
            char file[PEN_PATH_MAX];
            if (!safe_rel(p.entries[i].name) || !fs_join(file, sub, p.entries[i].name) ||
                !storage_save(exefs, p.entries[i].offset, p.entries[i].size, file)) {
                fprintf(stderr, "can't write exefs/%s\n", p.entries[i].name);
                pfs_free(&p);
                goto close;
            }
        }
        printf("  exefs: %d files\n", p.count);
        pfs_free(&p);
    }

    /* RomFS, patched with the update when there is one */
    if (!(rom = game_romfs(&h, msg, sizeof msg))) {
        fprintf(stderr, "%s\n", msg);
        goto close;
    } else {
        romfs r;
        extract_ctx *x = calloc(1, sizeof *x);
        if (!x || !romfs_open(&r, rom)) {
            fprintf(stderr, "the RomFS doesn't read (wrong keys or a damaged dump?)\n");
            free(x);
            goto close;
        }
        x->rom = rom;
        if (!fs_join(x->root, out, o->html ? "html" : "romfs")) {
            romfs_close(&r);
            free(x);
            goto close;
        }
        romfs_walk(&r, count_cb, x);
        if (!romfs_walk(&r, extract_cb, x) || x->failed) {
            fprintf(stderr, "\n%s\n", x->err[0] ? x->err : "the RomFS tables are damaged");
            romfs_close(&r);
            free(x);
            goto close;
        }
        printf("\r  romfs: %d files, %llu MB\n", x->files, (unsigned long long)(x->total >> 20));
        romfs_close(&r);
        free(x);
    }
    printf("done in %.1f s\n", (double)(clock() - t0) / CLOCKS_PER_SEC);
    rc = 0;
close:
    storage_close(rom);
    storage_close(exefs);
    game_close(&h);
done:
    library_free(lib);
    free(k);
    return rc;
}

static int cmd_nso(const cli_opts *o)
{
    char games[PEN_PATH_MAX], msg[256];
    keys_set *k;
    library *lib;
    const lib_game *g;
    game_handle h;
    storage *exefs;
    pfs p;
    int rc = 1;

    if (o->nargs < 1) {
        fprintf(stderr, "usage: penguin --cli nso <game id>\n");
        return 2;
    }
    launcher_games_dir(o->games, games, sizeof games);
    if (!(k = keys_or_die(o, games)))
        return 1;
    if (!(lib = scan_library(o, k, games, true))) {
        free(k);
        return 1;
    }
    if (!(g = pick_game(lib, o->args[0])) || !library_open_game(lib, g, &h, msg, sizeof msg)) {
        if (g)
            fprintf(stderr, "%s\n", msg);
        library_free(lib);
        free(k);
        return 1;
    }
    exefs = game_exefs(&h, msg, sizeof msg);
    if (exefs && pfs_open(&p, exefs, 0)) {
        rc = 0;
        for (int i = 0; i < p.count; i++) {
            storage *s = pfs_entry_storage(exefs, &p.entries[i]);
            nso m;
            char bid[41];
            if (strcmp(p.entries[i].name, "main.npdm") == 0) {
                storage_close(s);
                continue;
            }
            if (s && nso_load(&m, s, msg, sizeof msg)) {
                nso_build_id_hex(&m, bid);
                printf("%-8s build %s  text %08X+%-8X ro %08X+%-8X data %08X+%-8X bss %X\n", p.entries[i].name, bid,
                       m.text.mem_off, m.text.size, m.ro.mem_off, m.ro.size, m.data.mem_off, m.data.size, m.bss_size);
                nso_free(&m);
            } else {
                printf("%-8s %s\n", p.entries[i].name, msg);
                rc = 1;
            }
            storage_close(s);
        }
        pfs_free(&p);
    }
    storage_close(exefs);
    game_close(&h);
    library_free(lib);
    free(k);
    return rc;
}

static void verify_progress(const char *what, uint64_t done, uint64_t total, void *user)
{
    (void)user;
    printf("\r  %s: %3d%%", what, (int)(done * 100 / (total ? total : 1)));
    if (done == total)
        printf("\n");
    fflush(stdout);
}

static int cmd_verify(const cli_opts *o)
{
    char games[PEN_PATH_MAX], msg[256];
    keys_set *k;
    library *lib;
    const lib_game *g;
    game_handle h;
    int rc = 1;
    clock_t t0 = clock();

    if (o->nargs < 1) {
        fprintf(stderr, "usage: penguin --cli verify <game id>\n");
        return 2;
    }
    launcher_games_dir(o->games, games, sizeof games);
    if (!(k = keys_or_die(o, games)))
        return 1;
    if (!(lib = scan_library(o, k, games, true))) {
        free(k);
        return 1;
    }
    if ((g = pick_game(lib, o->args[0])) != NULL) {
        if (!library_open_game(lib, g, &h, msg, sizeof msg)) {
            fprintf(stderr, "%s\n", msg);
        } else {
            if (game_verify(&h, verify_progress, NULL, msg, sizeof msg)) {
                printf("%s: OK (%.1f s)\n", o->args[0], (double)(clock() - t0) / CLOCKS_PER_SEC);
                rc = 0;
            } else {
                printf("\n%s: %s\n", o->args[0], msg);
            }
            game_close(&h);
        }
    }
    library_free(lib);
    free(k);
    return rc;
}

/* Development: scripted presses, to test input without a person at the controller.
   PEN_DEBUG_PRESS=<ms>:<hex buttons>[:<hold ms>][,...] holds those buttons (for 150 ms unless
   given) that long after the game started; PEN_DEBUG_PRESS_FILE=<file> reads the same entries
   from a file, separated by commas or new lines (for scripts too long for the environment). */
typedef struct { uint64_t at, hold, bits; } press_entry;

static press_entry *presses;
static size_t npresses;

static void parse_presses(const char *p)
{
    size_t cap = 0;
    while (p && *p) {
        char *end;
        press_entry e = {0, 150, 0};
        while (*p == '\n' || *p == '\r' || *p == ' ' || *p == ',') p++;
        if (!*p) break;
        e.at = strtoull(p, &end, 10);
        if (*end != ':') break;
        e.bits = strtoull(end + 1, &end, 16);
        if (*end == ':') e.hold = strtoull(end + 1, &end, 10);
        if (npresses == cap) {
            press_entry *n = realloc(presses, (cap = cap ? cap * 2 : 256) * sizeof *n);
            if (!n) break;
            presses = n;
        }
        presses[npresses++] = e;
        p = end;
    }
}

static uint64_t debug_press(uint64_t started_ns)
{
    static bool loaded;
    uint64_t ms = (pen_now_ns() - started_ns) / 1000000u, held = 0;
    if (!loaded) {
        const char *file = getenv("PEN_DEBUG_PRESS_FILE");
        loaded = true;
        parse_presses(getenv("PEN_DEBUG_PRESS"));
        if (file) {
            FILE *f = fs_open(file, "rb");
            int64_t n = fs_size(file);
            char *text = n > 0 ? malloc((size_t)n + 1) : NULL;
            if (f && text && fread(text, 1, (size_t)n, f) == (size_t)n) {
                text[n] = 0;
                parse_presses(text);
            }
            free(text);
            if (f) fclose(f);
        }
    }
    for (size_t i = 0; i < npresses; i++)
        if (ms >= presses[i].at && ms < presses[i].at + presses[i].hold) held |= presses[i].bits;
    return held;
}

/* Development (the deep test): presses by game frame instead of time, so a run doesn't depend on
   how fast the PC is. PEN_INPUT=<first>-<last>:<hex buttons>[,...] holds the buttons from frame
   <first> to <last> (frames as presented, renderer_frames); PEN_INPUT_FILE=<file> reads the same
   entries from a file. */
typedef struct { unsigned first, last; uint64_t bits; } frame_press;

static frame_press *fpresses;
static size_t nfpresses;

static void parse_frame_presses(const char *p)
{
    size_t cap = 0;
    while (p && *p) {
        char *end;
        frame_press e = {0, 0, 0};
        while (*p == ',' || *p == '\n' || *p == '\r' || *p == ' ') p++;
        if (!*p) break;
        e.first = (unsigned)strtoul(p, &end, 10);
        if (*end != '-') break;
        e.last = (unsigned)strtoul(end + 1, &end, 10);
        if (*end != ':') break;
        e.bits = strtoull(end + 1, &end, 16);
        if (nfpresses == cap) {
            frame_press *n = realloc(fpresses, (cap = cap ? cap * 2 : 256) * sizeof *n);
            if (!n) break;
            fpresses = n;
        }
        fpresses[nfpresses++] = e;
        p = end;
    }
}

static uint64_t debug_frame_input(unsigned frame)
{
    static bool loaded;
    uint64_t held = 0;
    if (!loaded) {
        const char *file = getenv("PEN_INPUT_FILE");
        loaded = true;
        parse_frame_presses(getenv("PEN_INPUT"));
        if (file) {
            FILE *f = fs_open(file, "rb");
            int64_t n = fs_size(file);
            char *text = n > 0 ? malloc((size_t)n + 1) : NULL;
            if (f && text && fread(text, 1, (size_t)n, f) == (size_t)n) {
                text[n] = 0;
                parse_frame_presses(text);
            } else {
                LOGW(SUB_LAUNCHER, "can't read the input file %s", file);
            }
            free(text);
            if (f) fclose(f);
        }
    }
    for (size_t i = 0; i < nfpresses; i++)
        if (frame >= fpresses[i].first && frame <= fpresses[i].last) held |= fpresses[i].bits;
    return held;
}

/* Development: frame stepping, so a script (or a person at a prompt) can play one frame at a time.
   PEN_DEBUG_STEP=<folder>: the game is held between frames, its clock stopped and its sound
   paused, until <folder>/cmd.txt appears (write it elsewhere and rename it, so it's never read half
   written). Its lines run in order:
     run <frames> <hex buttons>   let that many frames through with those buttons held, then hold again
     peek <hex addr> <bytes>      guest memory, as hex                  poke <hex addr> <hex bytes>
     shot <file.bmp>              the picture on screen                 quit
   Lines after a run wait for it to end. Then <folder>/reply.txt is written: "frame <n>", then a
   line per peek ("peek <addr> <hex>", "peek <addr> -" when it isn't mapped). The script deletes
   reply.txt before sending the next command. */
static struct {
    bool on, held;
    unsigned until;          /* the frame to hold at */
    uint64_t bits;           /* buttons held while running */
    char dir[PEN_PATH_MAX];
    char *pending;           /* lines after a run */
    char reply[16384];
    size_t rlen;
} step;

static void step_reply(const char *fmt, ...)
{
    va_list ap;
    int n;
    if (step.rlen >= sizeof step.reply - 1) return;
    va_start(ap, fmt);
    n = vsnprintf(step.reply + step.rlen, sizeof step.reply - step.rlen, fmt, ap);
    va_end(ap);
    if (n > 0) step.rlen = step.rlen + (size_t)n < sizeof step.reply ? step.rlen + (size_t)n : sizeof step.reply - 1;
}

static void step_finish(void)
{
    char tmp[PEN_PATH_MAX], path[PEN_PATH_MAX];
    FILE *f;
    if (!fs_join(tmp, step.dir, "reply.tmp") || !fs_join(path, step.dir, "reply.txt")) return;
    if ((f = fs_open(tmp, "wb")) != NULL) {
        fprintf(f, "frame %u\n%.*s", renderer_frames(), (int)step.rlen, step.reply);
        fclose(f);
        fs_rename(tmp, path);
    }
    step.rlen = 0;
}

/* Runs the lines of a command until a run starts (the rest is kept for its end). Returns false to quit. */
static bool step_exec(const char *text)
{
    const char *p = text;
    while (p && *p) {
        char line[1024], *e;
        const char *nl = strchr(p, '\n');
        size_t n = nl ? (size_t)(nl - p) : strlen(p);
        if (n >= sizeof line) n = sizeof line - 1;
        memcpy(line, p, n);
        line[n] = 0;
        if (n && line[n - 1] == '\r') line[n - 1] = 0;
        p = nl ? nl + 1 : NULL;
        if (!strncmp(line, "run ", 4)) {
            unsigned frames = (unsigned)strtoul(line + 4, &e, 10);
            step.bits = strtoull(e, NULL, 16);
            step.until = renderer_frames() + (frames ? frames : 1);
            free(step.pending);
            step.pending = NULL;
            if (p && *p && (step.pending = malloc(strlen(p) + 1)) != NULL) memcpy(step.pending, p, strlen(p) + 1);
            step.held = false;
            kernel_clock_freeze(false);
            sound_set_paused(false);
            audio_output_hold(false);
            return true;
        } else if (!strncmp(line, "peek ", 5)) {
            uint32_t a = (uint32_t)strtoul(line + 5, &e, 16), len = (uint32_t)strtoul(e, NULL, 10);
            if (len > 4096) len = 4096;
            if (!len || !mem_ok(a, len, MEM_R)) { step_reply("peek %08X -\n", a); continue; }
            step_reply("peek %08X ", a);
            for (uint32_t k = 0; k < len; k++) step_reply("%02X", g_mem[a + k]);
            step_reply("\n");
        } else if (!strncmp(line, "poke ", 5)) {
            uint32_t a = (uint32_t)strtoul(line + 5, &e, 16), k = 0;
            while (*e == ' ') e++;
            for (; isxdigit((unsigned char)e[0]) && isxdigit((unsigned char)e[1]); e += 2, k++) {
                char hx[3] = {e[0], e[1], 0};
                if (!mem_ok(a + k, 1, MEM_R)) break;
                g_mem[a + k] = (uint8_t)strtoul(hx, NULL, 16);
            }
        } else if (!strncmp(line, "dump ", 5)) {   /* dump <hex addr> <hex size> <file>: raw guest memory */
            uint32_t a = (uint32_t)strtoul(line + 5, &e, 16), len = (uint32_t)strtoul(e, &e, 16);
            FILE *f;
            while (*e == ' ') e++;
            if (!len || !mem_ok(a, len, MEM_R) || (f = fs_open(e, "wb")) == NULL) { step_reply("dump %08X -\n", a); continue; }
            fwrite(g_mem + a, 1, len, f);
            fclose(f);
        } else if (!strcmp(line, "regions")) {   /* the mapped regions: region <base> <size> <perm> <state> */
            uint32_t a = 0;
            for (;;) {
                mem_region r;
                mem_query(a, &r);
                if (r.perm) step_reply("region %08X %08X %X %X\n", r.base, r.size, r.perm, r.state);
                if (!r.size || r.base + r.size <= a) break;
                a = r.base + r.size;
                if (!a) break;
            }
        } else if (!strncmp(line, "shot ", 5)) {
            if (!renderer_save_screen(line + 5)) step_reply("shot failed\n");
        } else if (!strcmp(line, "quit")) {
            return false;
        }
    }
    step_finish();
    return true;
}

/* Development (the deep test's cheats, deterministic mode): PEN_POKE_FILE=<file>, lines
   <first>-<last>:<hex address>=<hex bytes>[?<hex address>=<hex bytes>], writes those bytes into guest
   memory as each frame from <first> to <last> is presented (a value held there: hit points, a jump
   counter, a position). With a guard, only while the guard's bytes are in memory (the game's object
   is there, not something else that took its place between stages). */
typedef struct {
    unsigned first, last;
    uint32_t addr, len, guard_addr, guard_len;
    uint8_t bytes[16], guard[16];
} frame_poke;

static frame_poke *pokes;
static size_t npokes;

/* The hex bytes after the '=' at *e (at most 16); leaves *e after them. */
static uint32_t poke_bytes(char **e, uint8_t *out)
{
    char *s = *e + 1;
    uint32_t n = 0;
    for (; isxdigit((unsigned char)s[0]) && isxdigit((unsigned char)s[1]) && n < 16; s += 2) {
        char hx[3] = {s[0], s[1], 0};
        out[n++] = (uint8_t)strtoul(hx, NULL, 16);
    }
    *e = s;
    return n;
}

static void load_pokes(void)
{
    const char *file = getenv("PEN_POKE_FILE");
    int64_t n = file ? fs_size(file) : -1;
    FILE *f = n > 0 ? fs_open(file, "rb") : NULL;
    char *text = f ? malloc((size_t)n + 1) : NULL, *p, *e;
    size_t cap = 0;
    if (!text || fread(text, 1, (size_t)n, f) != (size_t)n) {
        if (file) LOGW(SUB_LAUNCHER, "can't read the poke file %s", file);
        free(text);
        if (f) fclose(f);
        return;
    }
    fclose(f);
    text[n] = 0;
    for (p = text; *p;) {
        frame_poke k;
        memset(&k, 0, sizeof k);
        while (*p == '\n' || *p == '\r' || *p == ' ' || *p == ',') p++;
        if (!*p) break;
        k.first = (unsigned)strtoul(p, &e, 10);
        if (*e != '-') break;
        k.last = (unsigned)strtoul(e + 1, &e, 10);
        if (*e != ':') break;
        k.addr = (uint32_t)strtoul(e + 1, &e, 16);
        if (*e != '=') break;
        k.len = poke_bytes(&e, k.bytes);
        if (*e == '?') {
            k.guard_addr = (uint32_t)strtoul(e + 1, &e, 16);
            if (*e != '=') break;
            k.guard_len = poke_bytes(&e, k.guard);
        }
        if (npokes == cap) {
            frame_poke *m = realloc(pokes, (cap = cap ? cap * 2 : 64) * sizeof *m);
            if (!m) break;
            pokes = m;
        }
        pokes[npokes++] = k;
        p = e;
    }
    free(text);
    LOGI(SUB_LAUNCHER, "%zu memory pokes from %s", npokes, file);
}

/* Deterministic mode's controller (hid_frame_presented, as the game presents a frame): the frame
   script, the buttons a frame-stepping run holds, and the pokes. */
static uint64_t det_buttons(unsigned frame)
{
    static bool loaded;
    if (!loaded) {
        loaded = true;
        load_pokes();
    }
    for (size_t i = 0; i < npokes; i++) {
        const frame_poke *k = &pokes[i];
        if (frame < k->first || frame > k->last || !mem_ok(k->addr, k->len, MEM_R)) continue;
        if (k->guard_len && (!mem_ok(k->guard_addr, k->guard_len, MEM_R) ||
                             memcmp(g_mem + k->guard_addr, k->guard, k->guard_len))) continue;
        memcpy(g_mem + k->addr, k->bytes, k->len);
    }
    return debug_frame_input(frame) | (step.on ? step.bits : 0);
}

/* Called every loop of the window while stepping is on: false to quit. */
static bool step_poll(void)
{
    char path[PEN_PATH_MAX];
    if (!step.held && renderer_frames() >= step.until) {
        char *rest = step.pending;
        step.held = true;
        step.pending = NULL;
        kernel_clock_freeze(true);
        sound_set_paused(true);
        audio_output_hold(true);
        if (rest) {
            bool go = step_exec(rest);
            free(rest);
            if (!go) return false;
        } else {
            step_finish();
        }
    }
    if (step.held && fs_join(path, step.dir, "cmd.txt") && fs_is_file(path)) {
        int64_t n = fs_size(path);
        FILE *f = fs_open(path, "rb");
        char *text = n >= 0 ? malloc((size_t)n + 1) : NULL;
        bool ok = f && text && fread(text, 1, (size_t)n, f) == (size_t)n, go = true;
        if (f) fclose(f);
        if (ok && fs_remove(path)) {   /* else it's still being written or held: the next poll tries again */
            text[n] = 0;
            go = step_exec(text);
        }
        free(text);
        if (!go) return false;
    }
    return true;
}

/* ---- the game window and its menu ---- */

static bool relaunch;            /* "Back to Launcher" was chosen */
static bool restart;             /* "Restart game" was chosen */
static bool from_launcher;       /* started from our launcher: the overlay offers Back to Launcher */
static bool remembered_portable;
static char remembered_data[PEN_PATH_MAX];

void launcher_set_from_launcher(bool on) { from_launcher = on; }

void launcher_remember_args(bool portable, const char *data_dir)
{
    remembered_portable = portable;
    snprintf(remembered_data, sizeof remembered_data, "%s", data_dir ? data_dir : "");
}

int launcher_run_cli(const char *const *args, int nargs, const char *log_path)
{
    char dir[PEN_PATH_MAX], exe[PEN_PATH_MAX];
    const char *argv[24];
    int n = 0;
#ifdef _WIN32
    const char *name = "penguin-cli.exe";   /* the console build: no window of its own */
#else
    const char *name = "penguin";
#endif
    if (nargs > 16 || !fs_exe_dir(dir) || !fs_join(exe, dir, name)) return -1;
    argv[n++] = exe;
    if (remembered_data[0]) { argv[n++] = "--data"; argv[n++] = remembered_data; }
    else if (remembered_portable) argv[n++] = "--portable";
    argv[n++] = "--cli";
    for (int k = 0; k < nargs; k++) argv[n++] = args[k];
    argv[n] = NULL;
    return proc_run(argv, log_path);
}

bool launcher_spawn_self(void)
{
    char dir[PEN_PATH_MAX], exe[PEN_PATH_MAX];
    const char *argv[5];
    int n = 0;
#ifdef _WIN32
    const char *name = "penguin.exe";   /* the launcher, also from penguin-cli.exe */
#else
    const char *name = "penguin";
#endif
    if (!fs_exe_dir(dir) || !fs_join(exe, dir, name)) return false;
    argv[n++] = exe;
    if (remembered_data[0]) { argv[n++] = "--data"; argv[n++] = remembered_data; }
    else if (remembered_portable) argv[n++] = "--portable";
    argv[n] = NULL;
    LOGI(SUB_LAUNCHER, "starting the launcher again: %s", exe);
    return proc_spawn(argv);
}

/* Restart game: the same version again, straight into play (as RecompLauncher's --play does). */
static bool spawn_game(const char *id)
{
    char dir[PEN_PATH_MAX], exe[PEN_PATH_MAX], play[96];
    const char *argv[6];
    int n = 0;
#ifdef _WIN32
    const char *name = "penguin.exe";
#else
    const char *name = "penguin";
#endif
    if (!fs_exe_dir(dir) || !fs_join(exe, dir, name)) return false;
    snprintf(play, sizeof play, "--play=%s", id);
    argv[n++] = exe;
    if (remembered_data[0]) { argv[n++] = "--data"; argv[n++] = remembered_data; }
    else if (remembered_portable) argv[n++] = "--portable";
    argv[n++] = play;
    if (from_launcher) argv[n++] = "--from-launcher";
    argv[n] = NULL;
    LOGI(SUB_LAUNCHER, "starting the game again: %s %s", exe, play);
    return proc_spawn(argv);
}

/* The settings the game window applies (penguin.ini: read with launcher/settings.c before the
   window opens, then kept by the overlay, which saves them as they change). */
static void apply_settings(const game_settings *s)
{
    win_set_fullscreen(s->fullscreen);
    win_set_vsync(s->vsync);
    renderer_set_smooth(s->smooth);
    renderer_set_frame_rate(s->frame_rate);
    renderer_set_scale(s->scale);   /* in play: applied between two frames */
    renderer_set_sharp(s->sharp_sprites ? SHARP_ALL : s->improved_fonts ? SHARP_TEXT : SHARP_OFF);
    {   /* the picture's shape, and the window's to match */
        static const int wide[SETTINGS_ASPECTS] = {16, 21, 32};
        int a = s->aspect >= 0 && s->aspect < SETTINGS_ASPECTS ? s->aspect : 0;
        renderer_set_aspect(wide[a], 9);
        win_set_shape(wide[a], 9);
    }
    sound_set_volume(s->volume / 100.0f);
    {   /* the button icons: the game's sheets are uploaded again when the style changes */
        static int style = -1;
        if (s->button_style != style) {
            buttons_set_style(s->button_style);
            if (style >= 0) renderer_reload_sheets();
            style = s->button_style;
        }
    }
}

/* The keyboard and controller bindings, from the overlay's Controls tab. */
static void configure_input(void)
{
    char keys[INPUT_KEYS][64], pads[INPUT_KEYS][64];
    const char *kp[INPUT_KEYS], *pp[INPUT_KEYS];
    for (int i = 0; i < INPUT_KEYS; i++) {
        char k[32];
        snprintf(k, sizeof k, "p1_key_%s", settings_action_ids[i]);
        snprintf(keys[i], sizeof keys[i], "%s", overlay_value(ovh_overlay(), k));
        snprintf(k, sizeof k, "p1_pad_%s", settings_action_ids[i]);
        snprintf(pads[i], sizeof pads[i], "%s", overlay_value(ovh_overlay(), k));
        kp[i] = keys[i];
        pp[i] = pads[i];
    }
    input_configure_names(kp);
    input_configure_pad(pp);
}

/* ---- saves: copying a folder tree ---- */

typedef struct { const char *from, *to; bool ok; int files; } copy_job;

static bool copy_file(const char *from, const char *to)
{
    FILE *in = fs_open(from, "rb"), *out = in ? fs_open(to, "wb") : NULL;
    char buf[65536];
    size_t n;
    bool ok = in && out;
    while (ok && (n = fread(buf, 1, sizeof buf, in)) > 0) ok = fwrite(buf, 1, n, out) == n;
    if (in && ferror(in)) ok = false;
    if (in) fclose(in);
    if (out && fclose(out) != 0) ok = false;
    return ok;
}

static bool copy_tree(const char *from, const char *to, int *files);

static bool copy_entry(const char *name, bool is_dir, void *user)
{
    copy_job *j = user;
    char a[PEN_PATH_MAX], b[PEN_PATH_MAX];
    if (!fs_join(a, j->from, name) || !fs_join(b, j->to, name)) { j->ok = false; return false; }
    if (is_dir) j->ok = copy_tree(a, b, &j->files);
    else if ((j->ok = copy_file(a, b))) j->files++;
    return j->ok;
}

static bool copy_tree(const char *from, const char *to, int *files)
{
    copy_job j = {from, to, true, 0};
    if (!fs_mkdirs(to)) return false;
    if (!fs_list_dir(from, copy_entry, &j)) j.ok = false;
    *files += j.files;
    return j.ok;
}

/* A version's number from its id's last part ("prinny1-west-1.0.3": 1.0.3 as 0x010003), 0 if none. */
static unsigned id_version(const char *id)
{
    const char *v = strrchr(id, '-');
    unsigned a = 0, b = 0, c = 0;
    if (!v || sscanf(v + 1, "%u.%u.%u", &a, &b, &c) < 2) return 0;
    return a << 16 | (b & 0xFF) << 8 | (c & 0xFF);
}

typedef struct { const char *saves, *id; size_t prefix; unsigned best; char from[96]; } carry_find;

static bool carry_entry(const char *name, bool is_dir, void *user)
{
    carry_find *f = user;
    char dir[PEN_PATH_MAX], save[PEN_PATH_MAX];
    unsigned v = id_version(name);
    if (!is_dir || strncmp(name, f->id, f->prefix) != 0 || strchr(name + f->prefix, '-') || strlen(name) >= sizeof f->from)
        return true;
    if (v && v < id_version(f->id) && v > f->best && fs_join(dir, f->saves, name) && fs_join(save, dir, "save") &&
        fs_is_dir(save)) {
        f->best = v;
        snprintf(f->from, sizeof f->from, "%s", name);
    }
    return true;
}

/* The console keeps one save per game across its updates; here each version has its folder
   (saves/<game id>). The first start of a version with no saves copies those of the newest older
   version of the same release that has some (the launcher shows only the newest version). Copied,
   not moved: the older version keeps its own. */
static void carry_saves(const char *saves, const char *id)
{
    char to[PEN_PATH_MAX], dir[PEN_PATH_MAX], from[PEN_PATH_MAX];
    const char *dash = strrchr(id, '-');
    carry_find f = {saves, id, 0, 0, ""};
    int files = 0;
    if (!dash || !id_version(id) || !fs_join(dir, saves, id) || !fs_join(to, dir, "save") || fs_is_dir(to)) return;
    f.prefix = (size_t)(dash - id) + 1;   /* "prinny1-west-" */
    fs_list_dir(saves, carry_entry, &f);
    if (!f.best || !fs_join(dir, saves, f.from) || !fs_join(from, dir, "save")) return;
    if (copy_tree(from, to, &files)) LOGI(SUB_LAUNCHER, "saves: %d files carried over from %s", files, f.from);
    else LOGW(SUB_LAUNCHER, "saves: can't carry them over from %s", f.from);
}

/* ---- the in-game overlay (platform/overlay_host.c, program/overlay.json) ---- */

typedef struct {
    kernel *kn;
    const launcher_play_opts *po;
    const char *id, *rdir;
    int native_modules;
    bool stop;              /* Restart or Back to Launcher: the game stops, then the program starts again */
    bool picture;           /* a picture setting changed: the paused game's frame is drawn again with it */
    game_settings set;
} play_ctx;

static void ov_choice_set(ov_choice *c, const char *label, const char *value)
{
    snprintf(c->label, sizeof c->label, "%s", label);
    snprintf(c->value, sizeof c->value, "%s", value);
}

static int play_list(void *user, const char *source, int player, ov_choice *out, int cap)
{
    play_ctx *p = user;
    int n = 0;
    (void)player;
    if (strcmp(source, "languages") == 0) {   /* only the ones this version has */
        uint32_t have = launcher_setting_languages(p->po->languages);
        for (int l = 0; l < SETTINGS_LANGUAGES && n < cap; l++)
            if (!have || (have >> l & 1)) {
                char v[8];
                snprintf(v, sizeof v, "%d", l);
                ov_choice_set(&out[n++], settings_language_names[l], v);
            }
        return n;
    }
    if (strcmp(source, "frame_rates") == 0) {
        static const int rates[] = {60, 120, 240, 360};
        int fps = renderer_game_fps();
        char label[32], v[8];
        if (fps) snprintf(label, sizeof label, "Original (%d FPS)", fps);
        else snprintf(label, sizeof label, "Original");
        ov_choice_set(&out[n++], label, "0");
        for (size_t k = 0; k < sizeof rates / sizeof rates[0] && n < cap; k++) {
            if (rates[k] == 60 && fps >= 55) continue;   /* the game's own rate already */
            snprintf(label, sizeof label, "%d FPS", rates[k]);
            snprintf(v, sizeof v, "%d", rates[k]);
            ov_choice_set(&out[n++], label, v);
        }
        return n;
    }
    return -1;
}

static bool play_text(void *user, const char *source, char *out, size_t cap)
{
    play_ctx *p = user;
    if (strcmp(source, "recompile_state") == 0) {
        size_t n;
        /* one short line: the row's second line */
        if (!p->native_modules) snprintf(out, cap, "Not loaded: the game runs on the interpreter");
        else snprintf(out, cap, "%d of %d modules native", p->native_modules, p->kn->img.count);
        n = strlen(out);
        if (p->rdir[0] && recomp_rebuild_requested(p->rdir)) {
            snprintf(out + n, cap - n, "  ·  recompile requested");
        } else if (p->rdir[0] && recomp_new_hint_count(p->rdir)) {
            size_t k = recomp_new_hint_count(p->rdir);
            snprintf(out + n, cap - n, "  ·  %zu new function%s to recompile", k, k == 1 ? "" : "s");
        }
        return true;
    }
    if (strcmp(source, "version") == 0) {
        snprintf(out, cap, "v%s  \xC2\xB7  %s", PEN_VERSION_STRING, p->id);
        return true;
    }
    return false;
}

static int play_has_action(void *user, const char *action)
{
    play_ctx *p = user;
    if (strcmp(action, "reset_recompilation") == 0) return p->rdir[0] != 0;
    if (strcmp(action, "restart") == 0) return 1;
    if (strcmp(action, "launcher") == 0) return from_launcher;
    return -1;
}

static bool play_action(void *user, const char *action, int player)
{
    play_ctx *p = user;
    (void)player;
    if (strcmp(action, "reset_recompilation") == 0) {
        if (!recomp_request_rebuild(p->rdir)) LOGW(SUB_LAUNCHER, "can't request a recompile in %s", p->rdir);
        return true;
    }
    if (strcmp(action, "restart") == 0 || strcmp(action, "launcher") == 0) {
        restart = action[0] == 'r';
        relaunch = !restart;
        p->stop = true;
        return true;
    }
    return false;
}

static void play_apply(void *user, const char *key, const char *value)
{
    play_ctx *p = user;
    game_settings was = p->set;
    (void)value;
    settings_read(ovh_settings(), &p->set);
    if (strncmp(key, "p1_key_", 7) == 0 || strncmp(key, "p1_pad_", 7) == 0) {
        configure_input();
        return;
    }
    if (strcmp(key, "game_docked") == 0 && p->set.docked != was.docked) applet_set_docked(p->kn, p->set.docked);
    apply_settings(&p->set);
    if (p->set.scale != was.scale || p->set.aspect != was.aspect || p->set.improved_fonts != was.improved_fonts ||
        p->set.sharp_sprites != was.sharp_sprites || p->set.smooth != was.smooth || p->set.button_style != was.button_style)
        p->picture = true;
}

/* The overlay's pad prompts follow the Button style setting, as the game's own button pictures do. */
static int play_pad_family(void *user, int family)
{
    play_ctx *p = user;
    (void)family;
    return p->set.button_style == BUTTONS_XBOX ? UIP_FAMILY_XBOX
           : p->set.button_style == BUTTONS_PLAYSTATION ? UIP_FAMILY_PLAYSTATION : UIP_FAMILY_SWITCH;
}

/* 0.1 exported the saves as a folder (penguin-saves-<id>/save/...): a file picked anywhere in its
   "save" folder imports that export. */
static bool play_import_dir(void *user, const char *picked, char *dir, size_t cap)
{
    char path[PEN_PATH_MAX];
    (void)user;
    snprintf(path, sizeof path, "%s", picked);
    for (;;) {
        char *slash = strrchr(path, '/'), *back = strrchr(path, '\\');
        if (back && (!slash || back > slash)) slash = back;
        if (!slash || slash == path) return false;
        *slash = 0;
        if (strcmp(fs_basename(path), "save") == 0 && fs_is_dir(path)) {
            slash = strrchr(path, '/');
            back = strrchr(path, '\\');
            if (back && (!slash || back > slash)) slash = back;
            if (!slash) return false;
            *slash = 0;
            snprintf(dir, cap, "%s", path);
            return true;
        }
    }
}

/* A picture setting shows at once: the paused game's last frame is drawn again with it. */
static void redraw_picture(kernel *kn)
{
    if (!renderer_refresh()) {
        /* no recorded frame to draw again: the paused game draws its next one (no input reaches it) */
        unsigned f0 = renderer_frames();
        uint64_t t0 = pen_now_ns();
        hid_input(&(pad_state){0});
        while (renderer_frames() == f0 && pen_now_ns() - t0 < 250000000u && kn->state == KS_RUNNING)
            renderer_service(4);
        LOGD(SUB_LAUNCHER, "picture setting: the game drew a frame with it (%u)", renderer_frames());
    }
}

/* development: PEN_DEBUG_MENU_INPUT=up,down,left,right,ok,back,next,prev,shot, one a pass; shot saves
   the window as shown to PEN_MENU_SCREEN-<n>.bmp */
static void debug_menu_input(void)
{
    static const char *next;
    static int shots;
    static const struct { const char *word; int nav; } words[] = {
        {"up", OVN_UP}, {"down", OVN_DOWN}, {"left", OVN_LEFT}, {"right", OVN_RIGHT}, {"ok", OVN_OK},
        {"back", OVN_BACK}, {"next", OVN_TAB_NEXT}, {"prev", OVN_TAB_PREV}};
    char word[8];
    int used = 0;
    if (!next) next = getenv("PEN_DEBUG_MENU_INPUT");
    if (!*next || sscanf(next, "%7[a-z]%n", word, &used) != 1) return;
    next += used;
    if (*next == ',') next++;
    LOGI(SUB_LAUNCHER, "PEN_DEBUG_MENU_INPUT: %s", word);
    for (size_t i = 0; i < sizeof words / sizeof words[0]; i++)
        if (strcmp(word, words[i].word) == 0) overlay_nav(ovh_overlay(), words[i].nav);
    if (strcmp(word, "shot") == 0 && getenv("PEN_MENU_SCREEN")) {
        char shot[PEN_PATH_MAX];
        snprintf(shot, sizeof shot, "%s-%d.bmp", getenv("PEN_MENU_SCREEN"), shots++);
        renderer_capture_next(shot);
    }
}

/* Runs the game in its window until it stops or the window closes. F1 (or L3+R3) opens the overlay,
   which pauses the game: the main thread stops taking frames, so the game's render thread waits,
   and the sound is cut. */
static void run_window(kernel *kn, const launcher_play_opts *po, uint64_t title_id, const char *id, const char *rdir,
                       int native_modules)
{
    uint64_t started = pen_now_ns();
    static play_ctx P;
    static canvas page;         /* the page of choices' layer, only while it is shown */
    bool swallow = false, debug_menu_done = false, was_open = false;
    bool choosing = false;      /* a page of choices from the game (its save slots) is shown */
    uint64_t choice_shown = 0, prev = 0;
    int choice_pages = 0;       /* pages shown so far (PEN_PAD_SCRIPT counts them) */
    const char *pad_script = getenv("PEN_PAD_SCRIPT");
    static choice_page cp;
    static web_choices waiting;
    unsigned exit_frame = getenv("PEN_EXIT_FRAME") ? (unsigned)strtoul(getenv("PEN_EXIT_FRAME"), NULL, 10) : 0;
    bool hidden = getenv("PEN_HIDDEN") != NULL, overlay_ok;
    unsigned stall_frame = 0;   /* the watchdog: the frame count last seen, since when, the next report */
    uint64_t stall_since = 0, stall_next = 0;
    ovh_config oc;
    char msg[256];

    (void)title_id;
    memset(&P, 0, sizeof P);
    P.kn = kn;
    P.po = po;
    P.id = id;
    P.rdir = rdir;
    P.native_modules = native_modules;
    {   /* 0.1's key bindings move to the overlay's names before it reads the ini */
        config *c = load_config();
        if (settings_migrate_keys(c) && !config_save(c, launcher_config_path()))
            LOGW(SUB_LAUNCHER, "can't save the settings to %s", launcher_config_path());
    }
    memset(&oc, 0, sizeof oc);
    oc.json = pen_overlay_json;
    oc.json_len = pen_overlay_json_len;
    oc.ini_path = launcher_config_path();
    oc.save_dir = kn->cfg.save_dir;
    oc.project.user = &P;
    oc.project.list = play_list;
    oc.project.text = play_text;
    oc.project.has_action = play_has_action;
    oc.project.action = play_action;
    oc.project.apply = play_apply;
    oc.project.pad_family = play_pad_family;
    oc.project.import_dir = play_import_dir;
    overlay_ok = ovh_init(&oc, msg, sizeof msg);
    if (!overlay_ok) LOGE(SUB_LAUNCHER, "the in-game overlay can't start: %s", msg);
    else win_set_event_hook(ovh_event);
    settings_read(overlay_ok ? ovh_settings() : load_config(), &P.set);
    P.set.docked = kn->cfg.docked;   /* what the game booted with */
    apply_settings(&P.set);
    if (overlay_ok) configure_input();
    if (getenv("PEN_DEBUG_STEP")) {   /* held from the start: the script's first run starts the game */
        snprintf(step.dir, sizeof step.dir, "%s", getenv("PEN_DEBUG_STEP"));
        fs_mkdirs(step.dir);
        step.on = true;
        step.until = 1;   /* runs freely to its first frame (a frozen clock could stall the boot), then holds */
    }
    /* the deep test has no one to choose: the page closes (PEN_WEB_SHOW=<ms>, development: shown anyway,
       and its selected entry chosen after that long) */
    applet_set_host_ui(!hidden || getenv("PEN_WEB_SHOW") || pad_script);
    if (pad_script && !input_virtual_attach())
        LOGW(SUB_CORE, "PEN_PAD_SCRIPT: no virtual gamepad");
    kernel_start(kn, po->steps);
    while (kn->state == KS_RUNNING) {
        pad_state pad;
        unsigned keys;
        uint64_t pressed;
        bool open;
        if (!win_pump()) {
            renderer_shutdown();   /* releases the game's thread if it waits on a frame */
            kernel_request_stop(kn, "the window was closed");
            break;
        }
        ovh_tick();
        if (ovh_request() == OVH_QUIT || P.stop) {
            ovh_save();
            renderer_shutdown();
            kernel_request_stop(kn, P.stop ? (restart ? "restart from the in-game menu" : "back to the launcher")
                                           : "quit from the in-game menu");
            break;
        }
        if (overlay_ok && win_fullscreen() != P.set.fullscreen) {   /* F11 switched it: the overlay's row follows */
            config_set(ovh_settings(), "video_fullscreen", win_fullscreen() ? "1" : "0");
            P.set.fullscreen = win_fullscreen();
            ovh_save();
        }
        keys = win_keys_pressed();
        input_read(&pad);
        if (hidden && !input_virtual_active()) {   /* the deep test: only the script plays (a controller touched meanwhile mustn't) */
            pad = (pad_state){0};
            keys = 0;
        }
        pad.buttons |= debug_press(started) | debug_frame_input(renderer_frames());
        if (getenv("PEN_DEBUG_SET")) {   /* development: PEN_DEBUG_SET=<frame>:<setting>=<n>,... changes a setting in play */
            static const char *next;
            unsigned f;
            char name[16];
            int v, used = 0;
            if (!next) next = getenv("PEN_DEBUG_SET");
            while (*next && sscanf(next, "%u:%15[a-z_]=%d%n", &f, name, &v, &used) == 3 && renderer_frames() >= f) {
                if (strcmp(name, "aspect") == 0) P.set.aspect = v;
                else if (strcmp(name, "scale") == 0) P.set.scale = v;
                else if (strcmp(name, "fps") == 0) P.set.frame_rate = v;
                else if (strcmp(name, "sprites") == 0) P.set.sharp_sprites = v != 0;
                else if (strcmp(name, "fonts") == 0) P.set.improved_fonts = v != 0;
                LOGI(SUB_LAUNCHER, "PEN_DEBUG_SET: frame %u, %s = %d", renderer_frames(), name, v);
                apply_settings(&P.set);
                if (getenv("PEN_DEBUG_REFRESH")) renderer_refresh();   /* as the menu does, the game held */
                next += used;
                if (*next == ',') next++;
            }
        }
        if (exit_frame && renderer_frames() >= exit_frame) {   /* development: the deep test's run length */
            renderer_shutdown();
            kernel_request_stop(kn, "the frame limit was reached (PEN_EXIT_FRAME)");
            break;
        }
        if (overlay_ok && !debug_menu_done && getenv("PEN_DEBUG_MENU") &&
            (getenv("PEN_DEBUG_MENU")[0] == 'f' ? renderer_frames() >= strtoul(getenv("PEN_DEBUG_MENU") + 1, NULL, 10)
                                                : pen_now_ns() - started > strtoull(getenv("PEN_DEBUG_MENU"), NULL, 10) * 1000000u)) {
            ovh_open();   /* development: open the overlay that many ms (f<n>: frames) after the start, once */
            debug_menu_done = true;
        }
        pressed = pad.buttons & ~prev;
        prev = pad.buttons;
        open = ovh_is_open();
        if (open && !was_open) {
            sound_set_paused(true);
            audio_output_hold(true);
        }
        if (!open && was_open) {
            sound_set_paused(false);
            audio_output_hold(false);
            renderer_set_overlay_layer(NULL, 0, 0, 0, 0, NULL, false);
            swallow = true;   /* the buttons that closed the overlay don't reach the game */
            cp.dirty = true;  /* a page of choices under it shows again */
        }
        was_open = open;
        if (open) {   /* drawn over the game's last frame; the game itself waits */
            int pw, ph;
            ovh_layer L;
            if (getenv("PEN_DEBUG_MENU_INPUT")) debug_menu_input();
            hid_input(&(pad_state){0});
            if (P.picture) {
                P.picture = false;
                redraw_picture(kn);
            }
            win_pixel_size(&pw, &ph);
            if (ovh_compose(pw, ph, &L)) {
                const uint8_t dim[4] = {L.dim_r, L.dim_g, L.dim_b, L.dim_a};
                renderer_set_overlay_layer(L.layer, L.x, L.y, L.w, L.h, dim, L.changed);
            }
            renderer_redraw();
            if (!P.set.vsync) pen_sleep_ns(10000000u);
            stall_since = 0;
            continue;
        }
        if (!choosing && applet_web_pending(kn, &waiting)) {
            win_mouse stale;
            win_take_mouse(&stale);   /* a click in the game before the page doesn't choose on it */
            choice_page_open(&cp, &waiting);   /* the game waits on its page until the player chooses */
            {   /* its header is the overlay's */
                const ov_def *def = overlay_ok ? ovh_overlay()->def : NULL;
                snprintf(cp.initials, sizeof cp.initials, "%s", def ? def->initials : "NS");
                snprintf(cp.game, sizeof cp.game, "%s", def ? def->game : "Prinny 1â¢" "2: Exploded and Reloaded");
                snprintf(cp.title, sizeof cp.title, "%s", def ? def->title : "Penguin Explosion");
            }
            choice_shown = pen_now_ns();
            choosing = true;
            choice_pages++;
        } else if (choosing) {
            int inputs[5], n = 0, r = CHOICE_NONE;
            if (pad_script) input_virtual_script(pad_script, choice_pages, (pen_now_ns() - choice_shown) / 1000000u);
            if (getenv("PEN_WEB_SHOW") && pen_now_ns() - choice_shown > strtoull(getenv("PEN_WEB_SHOW"), NULL, 10) * 1000000u)
                inputs[n++] = CHOICE_OK;
            if ((keys & WIN_KEY_UP) || (pressed & PAD_UP)) inputs[n++] = CHOICE_UP;
            if ((keys & WIN_KEY_DOWN) || (pressed & PAD_DOWN)) inputs[n++] = CHOICE_DOWN;
            if ((keys & WIN_KEY_ENTER) || (pressed & PAD_A)) inputs[n++] = CHOICE_OK;
            if ((keys & WIN_KEY_ESCAPE) || (pressed & PAD_B)) inputs[n++] = CHOICE_BACK;
            for (int i = 0; i < n && r == CHOICE_NONE; i++) r = choice_page_input(&cp, inputs[i]);
            {   /* the mouse */
                win_mouse m;
                int pw, ph;
                win_take_mouse(&m);
                win_pixel_size(&pw, &ph);
                if (r == CHOICE_NONE && (m.moved || m.clicked || m.wheel != 0))
                    r = choice_page_mouse(&cp, pw, ph, m.x, m.y, m.moved, m.clicked, m.wheel);
            }
            if (r != CHOICE_NONE) {
                applet_web_answer(kn, r);
                choosing = false;
                swallow = true;   /* the button that chose doesn't reach the game */
                renderer_set_overlay_layer(NULL, 0, 0, 0, 0, NULL, false);
                canvas_free(&page);   /* nothing of the page is kept while the game runs */
                ui_text_flush();
                uip_flush();
            }
        }
        if (choosing) {   /* drawn over the game's last frame; the game itself waits */
            int pw, ph, family, ok, back;
            const char *ok_name, *back_name;
            ov_layer L;
            bool changed;
            hid_input(&(pad_state){0});
            /* the prompts: the keyboard's, or the controller's A and B in the game's Button style */
            family = input_pad_used() ? play_pad_family(&P, UIP_FAMILY_XBOX) : UIP_FAMILY_KEYBOARD;
            input_pad_buttons(&ok_name, &back_name);
            ok = uip_pad_from_name(ok_name) >= 0 ? uip_pad_from_name(ok_name) : UIP_PAD_EAST;
            back = uip_pad_from_name(back_name) >= 0 ? uip_pad_from_name(back_name) : UIP_PAD_SOUTH;
            if (family != cp.family || ok != cp.pad_ok || back != cp.pad_back) {
                cp.family = family;
                cp.pad_ok = ok;
                cp.pad_back = back;
                cp.dirty = true;
            }
            win_pixel_size(&pw, &ph);
            choice_page_layer(pw, ph, &L);
            if (!page.px || page.w != L.w || page.h != L.h) {
                if (!canvas_resize(&page, L.w, L.h)) LOGE(SUB_LAUNCHER, "no memory for the page of choices");
                cp.dirty = true;
            }
            changed = cp.dirty && page.px;
            if (changed) {   /* drawn again only when it changed */
                canvas_clear(&page, ui_rgba(0, 0, 0, 0));
                choice_page_draw(&cp, &page, pw, ph);
            }
            if (changed && getenv("PEN_MENU_SHOT")) {   /* development: the window with the page */
                char shot[PEN_PATH_MAX];
                snprintf(shot, sizeof shot, "%s-choices-%d.bmp", getenv("PEN_MENU_SHOT"), choice_pages);
                renderer_capture_next(shot);
            }
            if (page.px) {
                const uint8_t dim[4] = {L.dim_r, L.dim_g, L.dim_b, L.dim_a};
                renderer_set_overlay_layer(page.px, L.x, L.y, L.w, L.h, dim, changed);
            }
            renderer_redraw();
            if (!P.set.vsync) pen_sleep_ns(10000000u);
            stall_since = 0;
            continue;
        }
        if (swallow) {   /* until everything is released */
            if (pad.buttons) pad = (pad_state){0};
            else swallow = false;
        }
        if (step.on) {
            if (!step_poll()) {
                renderer_shutdown();
                kernel_request_stop(kn, "quit by the frame-stepping script");
                break;
            }
            if (step.held) {   /* the game waits for its next frame to be taken */
                pen_sleep_ns(500000u);
                stall_since = 0;
                continue;
            }
            pad.buttons |= step.bits;
        }
        hid_input(&pad);
        renderer_service(4);
        {   /* no frame for 5 s (then every 30 s): log what every game thread is doing, for hangs */
            uint64_t now = pen_now_ns();
            if (renderer_frames() != stall_frame || !stall_since) {
                stall_frame = renderer_frames();
                stall_since = now;
                stall_next = now + 5000000000ull;
            } else if (now >= stall_next) {
                char why[96];
                snprintf(why, sizeof why, "no frame for %llu s after frame %u", (unsigned long long)((now - stall_since) / 1000000000u), stall_frame);
                kernel_log_threads(kn, why);
                stall_next = now + 30000000000ull;
            }
        }
        {   /* every 10 s: how busy each game thread keeps the CPU (millions of instructions per second),
               and how many of all instructions so far ran outside recompiled code */
            static uint64_t last_ns, last_steps[64];
            uint64_t now = pen_now_ns();
            if (!last_ns) last_ns = now;
            if (now - last_ns >= 10000000000ull) {
                char line[512];
                size_t len = 0;
                double secs = (double)(now - last_ns) / 1e9;
                for (int i = 0; i < kn->nthreads && i < 64 && len < sizeof line - 32; i++) {
                    uint64_t s = kn->threads[i]->cpu.steps;
                    double mips = (double)(s - last_steps[i]) / secs / 1e6;
                    if (mips >= 1.0) len += (size_t)snprintf(line + len, sizeof line - len, " %llx:%.0f", (unsigned long long)kn->threads[i]->id, mips);
                    last_steps[i] = s;
                }
                line[len] = 0;
                LOGI(SUB_CPU, "MIPS per thread (id:MIPS, idle ones left out):%s", line);
                {
                    uint64_t all = 0, loop = 0, single = 0, other = 0;
                    for (int i = 0; i < kn->nthreads; i++) {
                        all += kn->threads[i]->cpu.steps;
                        loop += kn->threads[i]->cpu.interp_steps;
                        single += kn->threads[i]->cpu.single_steps;
                        other += kn->threads[i]->cpu.other_steps;
                    }
                    if (all > other) {   /* the game's own instructions (the HLE thunks are Penguin Explosion's) */
                        double g = (double)(all - other);
                        LOGI(SUB_CPU, "game instructions so far: %llu, native %.3f%%, interpreted %.3f%% (code no library covers %.3f%%, "
                                      "single instructions %.3f%%); %llu in the HLE thunks",
                             (unsigned long long)(all - other), 100.0 * (g - (double)loop - (double)single) / g,
                             100.0 * (double)(loop + single) / g, 100.0 * (double)loop / g, 100.0 * (double)single / g,
                             (unsigned long long)other);
                    }
                }
                last_ns = now;
            }
        }
    }
    canvas_free(&page);
    win_set_event_hook(NULL);
    if (overlay_ok) ovh_shutdown();
}

static void recompile_progress(const char *what, int done, int total, void *user)
{
    (void)user;
    if (done < total) printf("  module %d/%d: %s\n", done + 1, total, what);
    fflush(stdout);
}

int launcher_play(storage *exefs, storage *rom, uint64_t title_id, const char *id, const launcher_play_opts *po)
{
    char msg[256], where[200], hints_dir[PEN_PATH_MAX] = "", rdir[PEN_PATH_MAX] = "";
    kernel *kn = calloc(1, sizeof *kn);
    kernel_config cfg;
    game_settings set;
    int rc = 1, native_modules = 0;
    clock_t t0;

    memset(&cfg, 0, sizeof cfg);
    cfg.romfs = rom;
    cfg.title_id = title_id;
    settings_read(load_config(), &set);   /* what the game reads at boot */
    cfg.language = (uint32_t)settings_language_pick(set.language, launcher_setting_languages(po->languages));   /* one this version has */
    LOGI(SUB_LAUNCHER, "console language: %s", settings_language_names[cfg.language]);
    snprintf(cfg.nickname, sizeof cfg.nickname, "%s", set.player);
    {
        char saves[PEN_PATH_MAX];
        if (fs_join(saves, paths_data_dir(), "saves") && fs_join(cfg.save_dir, saves, id))
            carry_saves(saves, id);
    }
    cfg.docked = set.docked;
    /* development (the deep test): one guest thread at a time on a virtual clock, input by frame from
       PEN_INPUT / PEN_INPUT_FILE, so a run repeats exactly */
    cfg.deterministic = getenv("PEN_DETERMINISTIC") != NULL;
    if (cfg.deterministic) hid_set_script(det_buttons);
    if (!kn || !kernel_boot(kn, exefs, &cfg, msg, sizeof msg)) {
        fprintf(stderr, "can't start the game: %s\n", msg);
    } else {
        kthread *t;
        a32_cpu *c;
        for (int i = 0; i < kn->img.count; i++)
            printf("  %-8s 0x%08X-0x%08X  build %s  %u symbols\n", kn->img.mods[i].name, kn->img.mods[i].base,
                   kn->img.mods[i].base + kn->img.mods[i].size, kn->img.mods[i].build_id, kn->img.mods[i].nsyms);
        {
            bool have_dir = recomp_dir_for(id, rdir, sizeof rdir);
            if (po->recompile) {   /* build the native code, don't run */
                clock_t r0 = clock();
                bool ok = have_dir && recomp_build(&kn->img, rdir, recompile_progress, NULL, msg, sizeof msg);
                if (ok) printf("recompiled into %s in %.1f s\n", rdir, (double)(clock() - r0) / CLOCKS_PER_SEC);
                else fprintf(stderr, "recompiling failed: %s\n", have_dir ? msg : "no folder for this game id");
                kernel_shutdown(kn);
                free(kn);
                return ok ? 0 : 1;
            }
            if (!have_dir) rdir[0] = 0;
            if (have_dir && !set.native) printf("  recompiled code: turned off in the settings\n");
            if (have_dir && set.native && !getenv("PEN_NO_RECOMP")) {
                int n = recomp_load(&kn->img, rdir);
                if (n) printf("  recompiled code: %d of %d modules (%s)\n", n, kn->img.count, rdir);
                if (n) snprintf(hints_dir, sizeof hints_dir, "%s", rdir);
                native_modules = n;
            }
        }
        kn->trace_svc = po->trace_svc;
        kn->trace_ipc = po->trace_ipc;
        t0 = clock();
        if (po->windowed) {
            char wmsg[256];
            game_settings ws;
            static const int win_w[SETTINGS_ASPECTS] = {1280, 1680, 1920}, win_h[SETTINGS_ASPECTS] = {720, 720, 540};
            settings_read(load_config(), &ws);   /* the window opens in the picture's shape */
            if (!win_open("Penguin Explosion", win_w[ws.aspect], win_h[ws.aspect], po->verbose, wmsg, sizeof wmsg)) {
                snprintf(kn->why, sizeof kn->why, "%s", wmsg);
            } else if (!renderer_init(wmsg, sizeof wmsg)) {
                snprintf(kn->why, sizeof kn->why, "%s", wmsg);
                win_close();
            } else {
                bool sound = sound_open(wmsg, sizeof wmsg);
                if (sound) audio_output_set(sound_push, NULL);
                else fprintf(stderr, "%s\n", wmsg);
                run_window(kn, po, title_id, id, rdir, native_modules);
                renderer_shutdown();
                kernel_join(kn);
                audio_output_set(NULL, NULL);
                if (sound) sound_close();
                win_close();
                if (relaunch && !launcher_spawn_self())
                    LOGW(SUB_LAUNCHER, "can't start the launcher again");
                if (restart && !spawn_game(id))
                    LOGW(SUB_LAUNCHER, "can't start the game again");
            }
        } else {
            kernel_run(kn, po->steps);
        }
        t = kn->stop_thread ? kn->stop_thread : kn->threads[0];
        c = &t->cpu;
        printf("\n%s\n", kn->why);
        LOGI(SUB_LAUNCHER, "the game stopped: %s", kn->why);   /* the launcher has no console: the log says why */
        if (hints_dir[0]) recomp_save_hints(hints_dir);
        printf("%d threads, %llu supervisor calls, %.2f s CPU\n", kn->nthreads, (unsigned long long)kn->svc_count,
               (double)(clock() - t0) / CLOCKS_PER_SEC);
        for (int i = 0; i < kn->nthreads; i++) {
            kthread *th = kn->threads[i];
            loader_describe(&kn->img, th->cpu.pc, where, sizeof where);
            printf("  thread %llx%s: %llu instructions, %s, at %s\n", (unsigned long long)th->id, th == t ? " (stopped it)" : "",
                   (unsigned long long)th->cpu.steps, th->exited ? "ended" : th->wait ? "waiting" : "running", where);
        }
        printf("thread %llx registers:\n", (unsigned long long)t->id);
        for (int r = 0; r < 16; r += 4)
            printf("  r%-2d %08X  r%-2d %08X  r%-2d %08X  r%-2d %08X\n", r, c->r[r], r + 1, c->r[r + 1], r + 2,
                   c->r[r + 2], r + 3, c->r[r + 3]);
        loader_describe(&kn->img, c->r[14], where, sizeof where);
        printf("  lr = %s\n  code addresses on the stack (a rough backtrace):\n", where);
        for (uint32_t sp = c->r[13], n = 0; n < 12 && mem_ok(sp, 4, MEM_R) && sp < c->r[13] + 0x2000; sp += 4) {
            uint32_t v = mem_rd32(sp);
            if (v < HOS_CODE_BASE || !mem_ok(v & ~3u, 4, MEM_X))
                continue;
            loader_describe(&kn->img, v, where, sizeof where);
            printf("    [sp+0x%03X] %08X  %s\n", sp - c->r[13], v, where);
            n++;
        }
        printf("  last instructions:\n");
        for (uint32_t j = 16; j > 0; j--) {
            uint32_t a = t->hist[(c->hist_pos - j) % A32_HIST];
            loader_describe(&kn->img, a, where, sizeof where);
            printf("    %08X %08X  %s\n", a, mem_ok(a, 4, MEM_R) ? mem_rd32(a) : 0, where);
        }
        rc = kn->state == KS_EXITED ? 0 : 1;
    }
    if (kn)
        kernel_shutdown(kn);
    free(kn);
    return rc;
}

static int boot_installed(const installed_game *ig, const launcher_play_opts *po)
{
    storage *exefs = install_exefs(ig), *rom = install_romfs(ig);
    launcher_play_opts p = *po;
    int rc = 1;
    p.languages = install_languages(ig);
    printf("%s %s from the installed copy in %s\n", ig->name[0] ? ig->name : ig->id, ig->display_version, ig->dir);
    if (exefs && rom) rc = launcher_play(exefs, rom, ig->title_id, ig->id, &p);
    else fprintf(stderr, "can't open the installed copy in %s\n", ig->dir);
    storage_close(rom);
    storage_close(exefs);
    return rc;
}

/* boot / run <game id>: from the installed copy when there is one (no dump or keys needed), else from
   the dump (--dump forces that). */
static int cmd_boot(const cli_opts *o, bool windowed, bool recompile)
{
    char games[PEN_PATH_MAX], msg[256], id[64];
    keys_set *k;
    library *lib;
    const lib_game *g;
    game_handle h;
    storage *exefs, *rom = NULL;
    installed_game ig;
    launcher_play_opts po = {o->steps, o->verbose, o->trace_svc, o->trace_ipc, windowed, recompile, 0};
    int rc = 1;

    if (o->nargs < 1) {
        fprintf(stderr, "usage: penguin --cli boot|run <game id> [--steps N] [--dump] [--trace-svc] [--trace-ipc]\n");
        return 2;
    }
    if (!o->dump && install_find(o->args[0], &ig))
        return boot_installed(&ig, &po);
    launcher_games_dir(o->games, games, sizeof games);
    if (!(k = keys_or_die(o, games)))
        return 1;
    if (!(lib = scan_library(o, k, games, true))) {
        free(k);
        return 1;
    }
    if (!(g = pick_game(lib, o->args[0])) || !library_open_game(lib, g, &h, msg, sizeof msg)) {
        if (g)
            fprintf(stderr, "%s\n", msg);
        library_free(lib);
        free(k);
        return 1;
    }
    exefs = game_exefs(&h, msg, sizeof msg);
    rom = exefs ? game_romfs(&h, msg, sizeof msg) : NULL;
    library_game_id(g, id, sizeof id);
    if (!exefs || !rom) fprintf(stderr, "can't start the game: %s\n", msg);
    else {
        po.languages = g->languages;
        rc = launcher_play(exefs, rom, g->app_id, id, &po);
    }
    storage_close(rom);
    storage_close(exefs);
    game_close(&h);
    library_free(lib);
    free(k);
    return rc;
}

/* install <game id>: copies the game out of the dump into the built dir. */
static void install_progress_print(uint64_t done, uint64_t total, void *user)
{
    int *last = user, pct = total ? (int)(done * 100 / total) : 100;
    if (pct / 10 != *last / 10) {
        printf("  %d%%\n", pct);
        fflush(stdout);
    }
    *last = pct;
}

static int cmd_install(const cli_opts *o)
{
    char games[PEN_PATH_MAX], msg[256], id[64], dir[PEN_PATH_MAX];
    keys_set *k;
    library *lib;
    const lib_game *g;
    int last = -1, rc = 1;
    if (o->nargs < 1) {
        fprintf(stderr, "usage: penguin --cli install <game id>\n");
        return 2;
    }
    launcher_games_dir(o->games, games, sizeof games);
    if (!(k = keys_or_die(o, games)))
        return 1;
    if (!(lib = scan_library(o, k, games, true))) {
        free(k);
        return 1;
    }
    if ((g = pick_game(lib, o->args[0])) != NULL) {
        library_game_id(g, id, sizeof id);
        install_dir_for(id, dir, sizeof dir);
        printf("installing %s into %s\n", id, dir);
        if (install_game(lib, g, install_progress_print, &last, NULL, msg, sizeof msg)) {
            printf("installed: penguin --cli run %s\n", id);
            rc = 0;
        } else {
            fprintf(stderr, "Install failed. %s\n", msg);
        }
    }
    library_free(lib);
    free(k);
    return rc;
}

/* ---- prepare: RecompLauncher's setup step ----
   penguin --data <folder> --cli prepare --prinny1=<dump> [--prinny1-update=<nsp>] [--keys=<prod.keys>]
   (and/or the same for prinny2). Each game given is copied out of the player's dump and recompiled,
   with "progress <0..1> <text>" lines; a file that isn't right is refused with "wrong-input <input id>
   <reason>". <data>/prepared-<game>.txt (the version id, the build ID and this program's version) is
   written last and removed first, so a build cut short never looks finished. */

static bool prepared_read(int game, char *line, size_t cap)
{
    char path[PEN_PATH_MAX], name[32];
    FILE *f;
    snprintf(name, sizeof name, "prepared-prinny%d.txt", game + 1);
    line[0] = 0;
    if (!fs_join(path, paths_data_dir(), name) || !(f = fs_open(path, "rb"))) return false;
    if (!fgets(line, (int)cap, f)) line[0] = 0;
    fclose(f);
    line[strcspn(line, "\r\n")] = 0;
    return line[0] != 0;
}

static void prepared_path(int game, char *path)
{
    char name[32];
    snprintf(name, sizeof name, "prepared-prinny%d.txt", game + 1);
    if (!fs_join(path, paths_data_dir(), name)) path[0] = 0;
}

static void prepare_progress(uint64_t done, uint64_t total, void *user)
{
    int *last = user, pct = total ? (int)(done * 100 / total) : 100;
    if (pct != *last) {
        printf("progress %.3f Copying the game out of your dump (%d%%)\n", 0.05 + 0.35 * pct / 100.0, pct);
        fflush(stdout);
    }
    *last = pct;
}

static int prepare_game(const cli_opts *o, keys_set *k, int game)
{
    static const char *const input[2] = {"prinny1", "prinny2"}, *const update_input[2] = {"prinny1-update", "prinny2-update"};
    static const char *const names[2] = {"Prinny: Can I Really Be the Hero?", "Prinny 2: Dawn of Operation Panties, Dood!"};
    library *lib = library_new(k);
    const lib_game *best = NULL;
    char id[64], msg[256], stamp[PEN_PATH_MAX], want[256], have[256];
    installed_game ig;
    int last = -1, rc = 1;
    bool other_game = false, untested = false;
    if (!lib) return 1;
    if (library_add_path(lib, o->game_file[game]) < 1) {
        printf("wrong-input %s That file can't be read as a Switch game (.xci or .nsp).\n", input[game]);
        library_free(lib);
        return 1;
    }
    if (o->update_file[game]) {   /* it must bring an update (a patch's content meta), not just be a file */
        int from = lib->nmetas;
        bool patch = false;
        library_add_path(lib, o->update_file[game]);
        for (int i = from; i < lib->nmetas; i++)
            if (lib->metas[i].meta.type == CNMT_PATCH) patch = true;
        if (!patch) {
            printf("wrong-input %s %s\n", update_input[game], lib->nmetas > from ? "That's a game, not an update. Choose the update's .nsp, or leave this row empty."
                                                                               : "That file can't be read as a Switch update (.nsp).");
            library_free(lib);
            return 1;
        }
    }
    library_resolve(lib);
    for (int i = 0; i < lib->ngames; i++) {   /* the newest version of this game the files make */
        const lib_game *g = &lib->games[i];
        if (!g->title || g->base < 0) continue;
        if (g->title->game != game + 1) { other_game = true; continue; }
        if (!best || g->version > best->version) best = g;
    }
    if (!best) {
        printf("wrong-input %s %s\n", input[game], other_game ? (game ? "That's Prinny 1. Choose your Prinny 2 here." : "That's Prinny 2. Choose your Prinny 1 here.")
                                                     : "That isn't Prinny (or your prod.keys can't open it). Choose your own dump of the game.");
        library_free(lib);
        return 1;
    }
    library_game_id(best, id, sizeof id);
    if (best->problem[0]) {   /* a ticket or a key missing: the dump can't be read as it is */
        printf("wrong-input %s %s\n", input[game], best->problem);
        library_free(lib);
        return 1;
    }
    if (!versions_playable(best->build)) {
        printf("wrong-input %s This is version %s, which isn't supported yet. Add the game's 1.0.3 update (an .nsp) in the update row, "
               "or choose a dump with it.\n", o->update_file[game] ? update_input[game] : input[game], best->build ? best->build->display : best->display_version);
        library_free(lib);
        return 1;
    }
    untested = best->build->support == BUILD_UNTESTED;
    snprintf(want, sizeof want, "%s %s %s", id, best->build_id, PEN_VERSION_STRING);
    prepared_path(game, stamp);
    if (prepared_read(game, have, sizeof have) && strcmp(have, want) == 0 && install_find(id, &ig)) {
        printf("progress 1 Already built\n");
        library_free(lib);
        return 0;
    }
    if (stamp[0]) fs_remove(stamp);
    printf("progress 0.02 %s %s\n", names[game], best->build ? best->build->display : "");
    fflush(stdout);
    if (install_find(id, &ig)) {   /* copied before (its own stamp is written last): a new release only recompiles */
        printf("progress 0.40 Already copied\n");
    } else if (!install_game(lib, best, prepare_progress, &last, NULL, msg, sizeof msg)) {
        printf("Copying the game failed: %s\n", msg);
        library_free(lib);
        return 1;
    }
    library_free(lib);
    if (!install_find(id, &ig)) {
        printf("The copied game can't be found in %s.\n", paths_data_dir());
        return 1;
    }
    printf("progress 0.45 Recompiling the game's code (a minute or two)\n");
    fflush(stdout);
    {
        launcher_play_opts po = {0, o->verbose, false, false, false, true, 0};
        if (boot_installed(&ig, &po) != 0) {
            printf("Recompiling failed: see the log in %s.\n", paths_log_dir());
            return 1;
        }
    }
    {
        FILE *f = stamp[0] ? fs_open(stamp, "wb") : NULL;
        if (f) {
            fprintf(f, "%s\n", want);
            rc = fclose(f) == 0 ? 0 : 1;
        }
    }
    if (rc == 0) printf("progress 1 %s is ready%s\n", names[game], untested ? " (an untested version: it may not work)" : "");
    return rc;
}

static int cmd_prepare(const cli_opts *o)
{
    keys_set *k;
    int rc = 0;
    bool any = false;
    if (!o->game_file[0] && !o->game_file[1]) {
        fprintf(stderr, "usage: penguin --cli prepare --prinny1=<dump> [--prinny1-update=<nsp>] "
                        "[--prinny2=<dump> [--prinny2-update=<nsp>]] [--keys=<prod.keys>] [--title-keys=<title.keys>]\n");
        return 2;
    }
    if (!(k = malloc(sizeof *k))) return 1;
    {
        char msg[512], games[PEN_PATH_MAX];
        launcher_games_dir(o->games, games, sizeof games);
        if (!launcher_load_keys(k, o->keys, games, msg, sizeof msg)) {
            printf("wrong-input prod %s Choose your Switch's prod.keys.\n", msg);
            free(k);
            return 1;
        }
        if (o->title_keys && !keys_load_titlekeys(k, o->title_keys)) {
            printf("wrong-input title That title.keys can't be read. Choose your Switch's title.keys, or leave it out.\n");
            free(k);
            return 1;
        }
    }
    for (int g = 0; g < 2; g++)
        if (o->game_file[g]) {
            any = true;
            if (prepare_game(o, k, g) != 0) rc = 1;
        }
    free(k);
    return any ? rc : 2;
}

/* RecompLauncher's Play: the game set up by prepare (its stamp names the version), else the newest
   installed one of it. 3 when there's none. */
int launcher_play_title(const char *which)
{
    installed_game list[16], ig;
    char line[256], id[64] = "";
    int game = strcmp(which, "prinny2") == 0 ? 1 : strcmp(which, "prinny1") == 0 ? 0 : -1, n;
    launcher_play_opts po = {0, false, false, false, true, false, 0};
    if (game < 0 && install_find(which, &ig)) {   /* a version's id (Restart game) */
        LOGI(SUB_LAUNCHER, "playing %s from %s (--play)", ig.id, ig.dir);
        return boot_installed(&ig, &po);
    }
    if (game < 0) {
        fprintf(stderr, "--play takes prinny1 or prinny2\n");
        return 2;
    }
    if (prepared_read(game, line, sizeof line)) sscanf(line, "%63s", id);
    if (!id[0] || !install_find(id, &ig)) {
        uint32_t best = 0;
        id[0] = 0;
        n = install_list(list, 16);
        for (int i = 0; i < n; i++)
            if (strncmp(list[i].id, which, 7) == 0 && list[i].id[7] == '-' && (!id[0] || list[i].version > best)) {
                snprintf(id, sizeof id, "%s", list[i].id);
                best = list[i].version;
            }
        if (!id[0] || !install_find(id, &ig)) {
            fprintf(stderr, "%s isn't set up yet\n", which);
            return 3;
        }
    }
    LOGI(SUB_LAUNCHER, "playing %s from %s (--play)", ig.id, ig.dir);
    return boot_installed(&ig, &po);
}

/* ---- vfs: the games' own archives ---- */

typedef struct {
    storage *rom;
    const cli_opts *o;
    const char *mode, *pattern;
    int archives, entries, failures, written;
} vfs_walk;

static bool vfs_cb(const char *path, uint64_t off, uint64_t size, void *user)
{
    vfs_walk *w = user;
    storage *s;
    vfs v;
    char msg[256];
    if (!fs_has_ext(path, ".vfs"))
        return true;
    if (!(s = storage_sub(w->rom, off, size)))
        return true;
    if (!vfs_open(&v, s, msg, sizeof msg)) {
        printf("%s: %s\n", path, msg);
        storage_close(s);
        w->failures++;
        return true;
    }
    w->archives++;
    printf("%s: %d directories, %d entries\n", path, v.ndirs, v.nfiles);
    for (int i = 0; i < v.nfiles; i++) {
        char name[600];
        vfs_path(&v, i, name, sizeof name);
        w->entries++;
        if (strcmp(w->mode, "list") == 0) {
            printf("  %-48s %10llu bytes  (%llu stored%s)\n", name, (unsigned long long)v.files[i].size,
                   (unsigned long long)v.files[i].stored, v.files[i].storage == 3 ? ", zstd" : "");
        } else if (strcmp(w->mode, "check") == 0) {
            uint8_t *d = vfs_read(&v, i, msg, sizeof msg);
            if (!d) {
                printf("  %s: %s\n", name, msg);
                w->failures++;
            }
            free(d);
        } else if (w->pattern && strstr(name, w->pattern)) {
            uint8_t *d = vfs_read(&v, i, msg, sizeof msg);
            char out[PEN_PATH_MAX], file[PEN_PATH_MAX], dir[PEN_PATH_MAX];
            FILE *f;
            if (!d) {
                printf("  %s: %s\n", name, msg);
                w->failures++;
                continue;
            }
            for (char *c = name; *c; c++)
                if (*c == '/' || *c == '\\' || *c == ':') *c = '_';
            if (fs_join(out, w->o->out, fs_basename(path)) && fs_join(file, out, name) && fs_dirname(dir, file) && fs_mkdirs(dir) &&
                (f = fs_open(file, "wb")) != NULL) {
                fwrite(d, 1, (size_t)v.files[i].size, f);
                fclose(f);
                w->written++;
            }
            free(d);
        }
    }
    vfs_close(&v);
    storage_close(s);
    return true;
}

static int cmd_vfs(const cli_opts *o)
{
    char games[PEN_PATH_MAX], msg[256];
    keys_set *k;
    library *lib;
    const lib_game *g;
    game_handle h;
    storage *rom = NULL;
    romfs r;
    vfs_walk w;
    int rc = 1;
    if (o->nargs < 2 || (strcmp(o->args[1], "list") != 0 && strcmp(o->args[1], "check") != 0 &&
                         (strcmp(o->args[1], "extract") != 0 || o->nargs < 3 || !o->out))) {
        fprintf(stderr, "usage: penguin --cli vfs <game id> list | check | extract <text in the name> --out <folder>\n");
        return 2;
    }
    launcher_games_dir(o->games, games, sizeof games);
    if (!(k = keys_or_die(o, games)))
        return 1;
    if (!(lib = scan_library(o, k, games, true))) {
        free(k);
        return 1;
    }
    if (!(g = pick_game(lib, o->args[0])) || !library_open_game(lib, g, &h, msg, sizeof msg)) {
        if (g)
            fprintf(stderr, "%s\n", msg);
        library_free(lib);
        free(k);
        return 1;
    }
    memset(&w, 0, sizeof w);
    w.o = o;
    w.mode = o->args[1];
    w.pattern = o->nargs > 2 ? o->args[2] : NULL;
    if ((rom = game_romfs(&h, msg, sizeof msg)) != NULL && romfs_open(&r, rom)) {
        w.rom = rom;
        romfs_walk(&r, vfs_cb, &w);
        romfs_close(&r);
        printf("%d archives, %d entries", w.archives, w.entries);
        if (strcmp(w.mode, "check") == 0) printf(", %d failed", w.failures);
        if (strcmp(w.mode, "extract") == 0) printf(", %d written", w.written);
        printf("\n");
        rc = w.failures ? 1 : 0;
    } else {
        fprintf(stderr, "can't read the RomFS: %s\n", msg);
    }
    storage_close(rom);
    game_close(&h);
    library_free(lib);
    free(k);
    return rc;
}

/* ---- maxwell: disassemble compiled shader code (development) ---- */

static int cmd_maxwell(const cli_opts *o)
{
    FILE *f;
    uint8_t *d;
    long n;
    size_t start = 0;
    mx_program prog;
    if (o->nargs < 1) {
        fprintf(stderr, "usage: penguin --cli maxwell <file with compiled shader code>\n");
        return 2;
    }
    if (!(f = fs_open(o->args[0], "rb"))) {
        fprintf(stderr, "can't open %s\n", o->args[0]);
        return 1;
    }
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    d = malloc((size_t)n + 8);
    if (!d || fread(d, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        free(d);
        return 1;
    }
    fclose(f);
    for (size_t i = 0; i + 4 <= (size_t)n; i += 4)
        if (d[i] == 0x78 && d[i + 1] == 0x56 && d[i + 2] == 0x34 && d[i + 3] == 0x12) {
            start = i;
            break;
        }
    if (!mx_program_parse(&prog, d + start, (size_t)n - start)) {
        fprintf(stderr, "no shader code found\n");
        free(d);
        return 1;
    }
    if (o->nargs > 1 && strcmp(o->args[1], "glsl") == 0) {
        mx_extra x = {0};
        mx_control ctl;
        char err[256];
        char *glsl;
        for (size_t i = 0; i + 4 <= (size_t)n; i += 4)
            if (d[i] == 0x34 && d[i + 1] == 0x12 && d[i + 2] == 0x76 && d[i + 3] == 0x98 && mx_read_control(d + i, (size_t)n - i, &ctl) &&
                start + ctl.pool_offset + ctl.pool_size <= (size_t)n) {
                x.const_pool = (const uint32_t *)(d + start + ctl.pool_offset);
                x.const_pool_words = ctl.pool_size / 4;
                break;
            }
        glsl = mx_to_glsl(&prog, &x, err, sizeof err);
        if (!glsl) fprintf(stderr, "can't translate: %s\n", err);
        else printf("%s", glsl);
        free(glsl);
        free(d);
        return glsl ? 0 : 1;
    }
    printf("code at 0x%zX, stage %d, %zu words\n  SPH:", start, prog.stage, prog.count);
    for (int i = 0; i < 20; i++) printf(" %08X", prog.sph[i]);
    printf("\n");
    for (size_t i = 0; i < prog.count; i++) {
        char line[256];
        mx_disasm(&prog, i, line, sizeof line);
        if (!mx_is_sched(i) || o->verbose) printf("%s\n", line);
    }
    free(d);
    return 0;
}

/* ---- the launcher's versions (launcher_project.c): list, prepare one, recompile ---- */

static const char *const *saved_argv;

void launcher_remember_argv(int argc, char **argv)
{
    (void)argc;
    saved_argv = (const char *const *)argv;   /* argv[argc] is NULL, as C promises */
}

const char *const *launcher_argv(void) { return saved_argv; }

int launcher_recompile(const char *id)
{
    installed_game ig;
    launcher_play_opts po = {0, false, false, false, false, true, 0};
    if (!install_find(id, &ig)) {
        fprintf(stderr, "%s isn't copied out of its dump yet\n", id);
        return 1;
    }
    return boot_installed(&ig, &po);
}

static int scan_versions(const char *folder, lv_entry *out, int cap)
{
    const launcher_provider *p = launcher_provider_active();
    char dir[PEN_PATH_MAX];
    launcher_games_dir(folder, dir, sizeof dir);
    return p->scan ? p->scan(p->user, dir, NULL, NULL, out, cap) : 0;
}

static int list_versions(const char *folder)
{
    static lv_entry e[LV_MAX_ENTRIES];
    int n = scan_versions(folder, e, LV_MAX_ENTRIES);
    for (int i = 0; i < n; i++)
        printf("%-24s %s %s (%s, %s): %s%s%s%s\n", e[i].id, e[i].name, e[i].version, e[i].format, e[i].region,
               lnc_entry_state_label(&e[i], e[i].state), e[i].untested ? ", untested" : "", e[i].problem[0] ? " - " : "", e[i].problem);
    if (!n) printf("no supported versions\n");
    return 0;
}

typedef struct { const char *status; } prep_ctx;

/* The launcher reads this file while it waits: "<0..1><TAB><what>". Also printed for a person. */
static void prep_progress(void *ctx, float done, const char *what)
{
    prep_ctx *c = ctx;
    printf("  %3d%%  %s\n", (int)(done * 100 + 0.5f), what ? what : "");
    fflush(stdout);
    if (c->status) {
        FILE *f = fs_open(c->status, "wb");
        if (f) {
            fprintf(f, "%.3f\t%s\n", (double)done, what ? what : "");
            fclose(f);
        }
    }
}

/* prepare <version id> [--status <file>]: the launcher's Recompile (copy out of the dump if needed,
   then recompile). Exit codes: 0 done, 1 failed, 3 no such version or it can't be recompiled. */
static int prepare_version(int argc, char **argv)
{
    static lv_entry e[LV_MAX_ENTRIES];
    const launcher_provider *p = launcher_provider_active();
    const char *id = NULL;
    prep_ctx ctx = {NULL};
    int n;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--status") == 0 && i + 1 < argc) ctx.status = argv[++i];
        else if (argv[i][0] != '-') id = argv[i];
    }
    n = scan_versions(NULL, e, LV_MAX_ENTRIES);
    for (int i = 0; i < n; i++) {
        char err[256] = "";
        if (!id || strcmp(e[i].id, id) != 0) continue;
        if (e[i].state == LV_NOT_FOUND || e[i].state == LV_CANT_RECOMPILE) {
            fprintf(stderr, "%s: %s\n", e[i].id, e[i].problem[0] ? e[i].problem : lnc_state_label(e[i].state));
            return 3;
        }
        printf("%s %s (%s %s)\n", e[i].addon ? "importing" : "recompiling", e[i].id, e[i].name, e[i].version);
        if (!p->prepare || !p->prepare(p->user, &e[i], prep_progress, &ctx, err, sizeof err)) {
            fprintf(stderr, "%s: %s\n", e[i].id, err[0] ? err : "failed");
            LOGE(SUB_LAUNCHER, "prepare %s: %s", e[i].id, err[0] ? err : "failed");
            return 1;
        }
        return 0;
    }
    fprintf(stderr, "no version \"%s\"\n", id ? id : "");
    return 3;
}

static void help(void)
{
    printf("penguin --cli <command> [options]\n\n"
           "  scan [folder]          list the dumps and the games in them (default: the games folder)\n"
           "  identify <file>        everything inside one NSP or XCI\n"
           "  keys                   check the keys file\n"
           "  extract <game id>      write a game's ExeFS and RomFS (update applied) to a folder\n"
           "  nso <game id>          load and check the game's executables\n"
           "  verify <game id>       check the game's files against the dump's hashes\n"
           "  install <game id>      copy the game out of the dump (update applied) so it runs without the dump\n"
           "  recompile <game id>    turn the game's code into native code (penguin-tcc), used by boot and run\n"
           "  boot <game id>         start the game in the interpreter (no window) and report where it stops\n"
           "  run <game id>          start the game in a window (OpenGL 4.5); the installed copy if there is one\n"
           "  vfs <game id> list|check|extract <text> --out <folder>   the game's VFS3 archives\n"
           "  prepare --prinny1=<dump> [--prinny1-update=<nsp>] [--prinny2=<dump> [--prinny2-update=<nsp>]]\n"
           "                         [--keys=<prod.keys>] [--title-keys=<title.keys>]\n"
           "                         set the games up from those files: copy and recompile (RecompLauncher's setup step)\n"
           "  prepare <version id> [--status <file>]   the launcher's Recompile: copy out of the dump if needed, then recompile\n"
           "  launcher-list [folder] the supported versions and their state, as the launcher shows them\n"
           "  launcher-shot ...      a PNG of the launcher (launcher-shot --help)\n"
           "  help                   this text\n\n"
           "options:\n"
           "  --keys <file>, --keys=<file>  the prod.keys to use (default: games folder, then the data folder)\n"
           "  --games <folder>       where the dumps are\n"
           "  --out <folder>         extract: where to write (default: recompiled/<game>/<region>-<version>)\n"
           "  --html                 extract: the game's HTML documents (the pages it shows through the web applet)\n"
           "  --steps <n>            boot/run: stop after n main-thread instructions\n"
           "  --trace-svc            boot/run: log every supervisor call\n"
           "  --trace-ipc            boot/run: log every service command\n"
           "  --dump                 boot/run: start from the dump even if the game is installed\n"
           "  -v                     more detail\n");
}

int launcher_cli(int argc, char **argv)
{
    cli_opts o;
    const char *cmd = argc > 0 ? argv[0] : "help";
    /* the template launcher's commands (their own options) */
    if (strcmp(cmd, "launcher-shot") == 0) return launcher_shot(argc - 1, argv + 1);
    if (strcmp(cmd, "launcher-list") == 0) return list_versions(argc > 1 ? argv[1] : NULL);
    if (strcmp(cmd, "prepare") == 0 && argc > 1 && argv[1][0] != '-') return prepare_version(argc, argv);
    if (!parse_opts(argc - 1, argv + 1, &o))
        return 2;
    if (strcmp(cmd, "scan") == 0) return cmd_scan(&o);
    if (strcmp(cmd, "identify") == 0) return cmd_identify(&o);
    if (strcmp(cmd, "keys") == 0) return cmd_keys(&o);
    if (strcmp(cmd, "extract") == 0) return cmd_extract(&o);
    if (strcmp(cmd, "nso") == 0) return cmd_nso(&o);
    if (strcmp(cmd, "verify") == 0) return cmd_verify(&o);
    if (strcmp(cmd, "install") == 0) return cmd_install(&o);
    if (strcmp(cmd, "prepare") == 0) return cmd_prepare(&o);
    if (strcmp(cmd, "boot") == 0) return cmd_boot(&o, false, false);
    if (strcmp(cmd, "recompile") == 0) return cmd_boot(&o, false, true);
    if (strcmp(cmd, "run") == 0) return cmd_boot(&o, true, false);
    if (strcmp(cmd, "vfs") == 0) return cmd_vfs(&o);
    if (strcmp(cmd, "maxwell") == 0) return cmd_maxwell(&o);
    if (strcmp(cmd, "help") == 0 || strcmp(cmd, "--help") == 0) {
        help();
        return 0;
    }
    fprintf(stderr, "unknown command '%s'\n\n", cmd);
    help();
    return 2;
}
