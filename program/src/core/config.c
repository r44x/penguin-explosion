#include "core/config.h"
#include "core/fs.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void config_init(config *c) { memset(c, 0, sizeof *c); }

void config_free(config *c)
{
    for (int i = 0; i < c->count; i++)
        free(c->e[i].val);
    free(c->e);
    memset(c, 0, sizeof *c);
}

static char *trim(char *s)
{
    char *e;
    while (isspace((unsigned char)*s))
        s++;
    e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1]))
        *--e = 0;
    return s;
}

bool config_load(config *c, const char *path)
{
    char line[CONFIG_KEY_MAX + CONFIG_VAL_MAX + 8];
    FILE *f = fs_open(path, "r");
    config_free(c);
    if (!f)
        return !fs_is_file(path);
    while (fgets(line, sizeof line, f)) {
        char *eq, *k = trim(line);
        if (*k == 0 || *k == '#' || *k == ';')
            continue;
        eq = strchr(k, '=');
        if (!eq)
            continue;
        *eq = 0;
        config_set(c, trim(k), trim(eq + 1));
    }
    fclose(f);
    return true;
}

bool config_save(const config *c, const char *path)
{
    char tmp[PEN_PATH_MAX];
    FILE *f;
    if (strlen(path) + 5 > sizeof tmp)
        return false;
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    f = fs_open(tmp, "w");
    if (!f)
        return false;
    fputs("# Penguin Explosion settings - written by the launcher/overlay\n", f);
    for (int i = 0; i < c->count; i++)
        fprintf(f, "%s=%s\n", c->e[i].key, c->e[i].val);
    if (fclose(f) != 0)
        return false;
    return fs_rename(tmp, path);
}

const char *config_get(const config *c, const char *key, const char *fallback)
{
    for (int i = 0; i < c->count; i++)
        if (strcmp(c->e[i].key, key) == 0)
            return c->e[i].val;
    return fallback;
}

void config_unset(config *c, const char *key)
{
    for (int i = 0; i < c->count; i++)
        if (strcmp(c->e[i].key, key) == 0) {
            free(c->e[i].val);
            /* keep the file's order */
            memmove(&c->e[i], &c->e[i + 1], (size_t)(c->count - i - 1) * sizeof c->e[0]);
            c->count--;
            return;
        }
}

bool config_set(config *c, const char *key, const char *val)
{
    int i;
    char *v;
    size_t n = strlen(val);
    if (strlen(key) >= CONFIG_KEY_MAX || n >= CONFIG_VAL_MAX || strchr(val, '\n'))
        return false;
    for (i = 0; i < c->count; i++)
        if (strcmp(c->e[i].key, key) == 0)
            break;
    v = malloc(n + 1);
    if (!v)
        return false;
    memcpy(v, val, n + 1);
    if (i == c->count) {
        if (c->count == c->cap) {
            int cap = c->cap ? c->cap * 2 : 32;
            config_entry *e = realloc(c->e, (size_t)cap * sizeof *e);
            if (!e) {
                free(v);
                return false;
            }
            c->e = e;
            c->cap = cap;
        }
        strcpy(c->e[i].key, key);
        c->count++;
    } else {
        free(c->e[i].val);
    }
    c->e[i].val = v;
    return true;
}
