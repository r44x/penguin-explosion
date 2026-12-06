/* Tiny key=value config (penguin.ini). Lines starting with # or ; are comments. The entries grow as
   needed (the overlay keeps a few hundred: every player's bindings); config_free releases them. */
#ifndef PEN_CORE_CONFIG_H
#define PEN_CORE_CONFIG_H

#include <stdbool.h>

#define CONFIG_KEY_MAX 64
#define CONFIG_VAL_MAX 1024

typedef struct {
    char key[CONFIG_KEY_MAX];
    char *val;
} config_entry;

typedef struct {
    int count, cap;
    config_entry *e;
} config;

void config_init(config *c);
void config_free(config *c);
bool config_load(config *c, const char *path);   /* missing file -> true, empty */
bool config_save(const config *c, const char *path);
const char *config_get(const config *c, const char *key, const char *fallback);
bool config_set(config *c, const char *key, const char *val);
void config_unset(config *c, const char *key);   /* removes the key, if present */

#endif
