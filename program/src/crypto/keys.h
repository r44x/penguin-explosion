/* The user's console keys (prod.keys, optional title.keys). Never copied or stored elsewhere:
 * only read from the file the user provides. */
#ifndef PEN_CRYPTO_KEYS_H
#define PEN_CRYPTO_KEYS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define KEYS_GENERATIONS 0x20
#define KEYS_MAX_TITLEKEYS 256

typedef struct {
    uint8_t rights_id[16];
    uint8_t key[16];          /* encrypted with titlekek, as in title.keys and tickets */
} keys_titlekey;

typedef struct {
    bool have_header_key;
    uint8_t header_key[32];
    bool have_kaek[KEYS_GENERATIONS];            /* key_area_key_application_XX */
    uint8_t kaek[KEYS_GENERATIONS][16];
    bool have_titlekek[KEYS_GENERATIONS];
    uint8_t titlekek[KEYS_GENERATIONS][16];
    int titlekey_count;                          /* from title.keys and from tickets in dumps */
    keys_titlekey titlekeys[KEYS_MAX_TITLEKEYS];
    char path[1024];                             /* the prod.keys that was loaded */
} keys_set;

void keys_init(keys_set *k);
/* Loads prod.keys (or keys.txt). Missing derived keys are computed from the master keys and sources
 * when those are present. msg gets a one-line reason on failure. */
bool keys_load(keys_set *k, const char *path, char *msg, size_t cap);
/* Optional: title.keys (rights_id = titlekey per line). */
bool keys_load_titlekeys(keys_set *k, const char *path);
void keys_add_titlekey(keys_set *k, const uint8_t rights_id[16], const uint8_t key[16]);
const uint8_t *keys_find_titlekey(const keys_set *k, const uint8_t rights_id[16]);

/* Looks for prod.keys / keys.txt (and title.keys beside it) in each folder, in order; loads the first found. */
bool keys_find_and_load(keys_set *k, const char *const *dirs, int ndirs, char *msg, size_t cap);

/* Parses "0a1B.." into out; false unless exactly n bytes of hex. */
bool keys_parse_hex(const char *s, uint8_t *out, size_t n);

#endif
