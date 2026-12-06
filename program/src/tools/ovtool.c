/* penguin-ovtool: the build's helper for program/overlay.json (no SDL).
     ovtool check <overlay.json>                      reads it; errors as "file: line N: what"
     ovtool embed <overlay.json> <out.c> <symbol>     the same, then writes it as a C array
     ovtool manifest <overlay.json> <recomplauncher.json> [--check]
                                                      rewrites the manifest's "settings" from it
                                                      (--check: only says whether it is current)
   The build embeds the definition (a JSON error fails the build) and keeps the manifest's settings
   in step with the overlay, so RecompLauncher offers the same options as F1. */
#include "core/json.h"
#include "ui/overlay_def.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *read_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    char *buf;
    long n;
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0 || (n = ftell(f)) < 0 || fseek(f, 0, SEEK_SET) != 0) { fclose(f); return NULL; }
    buf = malloc((size_t)n + 1);
    if (buf && fread(buf, 1, (size_t)n, f) != (size_t)n) { free(buf); buf = NULL; }
    fclose(f);
    if (buf) { buf[n] = 0; *len = (size_t)n; }
    return buf;
}

static bool load(const char *path, ov_def *d, char **text, size_t *len)
{
    char err[256];
    *text = read_file(path, len);
    if (!*text) { fprintf(stderr, "%s: cannot read\n", path); return false; }
    if (!ov_def_load(d, *text, *len, err, sizeof err)) {
        fprintf(stderr, "%s: %s\n", path, err);
        return false;
    }
    return true;
}

static int embed(const char *json, const char *out, const char *sym)
{
    ov_def d;
    char *text;
    size_t len;
    FILE *f;
    if (!load(json, &d, &text, &len)) return 1;
    ov_def_free(&d);
    f = fopen(out, "wb");
    if (!f) { fprintf(stderr, "%s: cannot write\n", out); free(text); return 1; }
    fprintf(f, "/* Generated from overlay.json by penguin-ovtool: do not edit. */\n#include <stddef.h>\n\n");
    fprintf(f, "const char %s[] = {", sym);
    /* bytes past 127 (UTF-8) as '\xNN', which fits a char whether it is signed or not */
    for (size_t i = 0; i < len; i++) {
        unsigned char b = (unsigned char)text[i];
        fprintf(f, b < 128 ? "%s%d," : "%s'\\x%02X',", i % 24 ? "" : "\n    ", b);
    }
    fprintf(f, "\n    0};\nconst size_t %s_len = %zu;\n", sym, len);
    free(text);
    return fclose(f) == 0 ? 0 : 1;
}

static int manifest(const char *json, const char *path, bool check)
{
    ov_def d;
    char *text, *man, *settings, *result, err[256];
    size_t len, mlen, cap = 1 << 20, indent = 0, ls;
    json_value *root;
    const json_value *v;
    int rc = 1;
    if (!load(json, &d, &text, &len)) return 1;
    free(text);
    man = read_file(path, &mlen);
    if (!man) { fprintf(stderr, "%s: cannot read\n", path); ov_def_free(&d); return 1; }
    root = json_parse(man, mlen, err, sizeof err);
    if (!root) { fprintf(stderr, "%s: %s\n", path, err); free(man); ov_def_free(&d); return 1; }
    v = json_get(root, "settings");
    if (!v || v->type != JSON_ARRAY) {
        fprintf(stderr, "%s: needs a top-level \"settings\": [] for the overlay's settings\n", path);
        goto done;
    }
    /* indent the array like the line that holds "settings" */
    for (ls = v->start; ls > 0 && man[ls - 1] != '\n'; ls--) {}
    while (man[ls + indent] == ' ') indent++;
    settings = malloc(cap);
    result = malloc(mlen + cap);
    if (!settings || !result || !ov_def_manifest_settings(&d, settings, cap, (int)indent)) {
        fprintf(stderr, "%s: out of memory\n", path);
        free(settings);
        free(result);
        goto done;
    }
    memcpy(result, man, v->start);
    strcpy(result + v->start, settings);
    strcat(result + v->start, man + v->end);
    if (strcmp(result, man) == 0) {
        rc = 0;
    } else if (check) {
        fprintf(stderr, "%s: its settings differ from overlay.json: build the project to update it\n", path);
    } else {
        FILE *f = fopen(path, "wb");
        if (f && fwrite(result, 1, strlen(result), f) == strlen(result) && fclose(f) == 0) {
            printf("%s: settings updated from overlay.json\n", path);
            rc = 0;
        } else {
            fprintf(stderr, "%s: cannot write\n", path);
        }
    }
    free(settings);
    free(result);
done:
    json_free(root);
    free(root);
    free(man);
    ov_def_free(&d);
    return rc;
}

int main(int argc, char **argv)
{
    if (argc == 3 && strcmp(argv[1], "check") == 0) {
        ov_def d;
        char *text;
        size_t len;
        if (!load(argv[2], &d, &text, &len)) return 1;
        printf("%s: %d rows, up to %d players\n", argv[2], d.nrows, d.max_players);
        ov_def_free(&d);
        free(text);
        return 0;
    }
    if (argc == 5 && strcmp(argv[1], "embed") == 0) return embed(argv[2], argv[3], argv[4]);
    if ((argc == 4 || argc == 5) && strcmp(argv[1], "manifest") == 0)
        return manifest(argv[2], argv[3], argc == 5 && strcmp(argv[4], "--check") == 0);
    fprintf(stderr, "usage: penguin-ovtool check <overlay.json>\n"
                    "       penguin-ovtool embed <overlay.json> <out.c> <symbol>\n"
                    "       penguin-ovtool manifest <overlay.json> <recomplauncher.json> [--check]\n");
    return 2;
}
