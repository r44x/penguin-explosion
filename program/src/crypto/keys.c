#include "crypto/keys.h"
#include "crypto/aes.h"
#include "core/fs.h"
#include "core/log.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void keys_init(keys_set *k) { memset(k, 0, sizeof *k); }

static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool keys_parse_hex(const char *s, uint8_t *out, size_t n)
{
    size_t i = 0;
    for (; i < n; i++) {
        int hi = hexval((unsigned char)s[2 * i]), lo;
        if (hi < 0)
            return false;
        lo = hexval((unsigned char)s[2 * i + 1]);
        if (lo < 0)
            return false;
        out[i] = (uint8_t)(hi << 4 | lo);
    }
    return hexval((unsigned char)s[2 * n]) < 0;
}

/* Splits "name = value" into lowercase name and value; false for comments and blank lines. */
static bool split_line(char *line, char **name, char **val)
{
    char *eq = strchr(line, '='), *e;
    if (!eq)
        eq = strchr(line, ',');
    if (!eq)
        return false;
    *eq = 0;
    *name = line;
    *val = eq + 1;
    while (isspace((unsigned char)**name)) (*name)++;
    while (isspace((unsigned char)**val)) (*val)++;
    for (e = *name + strlen(*name); e > *name && isspace((unsigned char)e[-1]);) *--e = 0;
    for (e = *val + strlen(*val); e > *val && isspace((unsigned char)e[-1]);) *--e = 0;
    for (e = *name; *e; e++) *e = (char)tolower((unsigned char)*e);
    return **name && **name != '#' && **name != ';';
}

/* name_XX -> XX, or -1 */
static int gen_suffix(const char *name, const char *prefix)
{
    size_t n = strlen(prefix);
    int hi, lo;
    if (strncmp(name, prefix, n) != 0 || strlen(name) != n + 2)
        return -1;
    hi = hexval((unsigned char)name[n]);
    lo = hexval((unsigned char)name[n + 1]);
    if (hi < 0 || lo < 0 || hi * 16 + lo >= KEYS_GENERATIONS)
        return -1;
    return hi * 16 + lo;
}

typedef struct {
    bool have_master[KEYS_GENERATIONS];
    uint8_t master[KEYS_GENERATIONS][16];
    bool have_kek_src, have_key_src, have_kaek_src, have_titlekek_src, have_header_kek_src, have_header_key_src;
    uint8_t kek_src[16], key_src[16], kaek_src[16], titlekek_src[16], header_kek_src[16], header_key_src[32];
} sources;

/* Nintendo's generate_kek: master key -> kek -> source kek -> key */
static void generate_kek(const uint8_t src[16], const uint8_t master[16], const uint8_t kek_seed[16],
                         const uint8_t key_seed[16], uint8_t out[16])
{
    uint8_t kek[16], src_kek[16];
    aes128_ecb_decrypt(master, kek_seed, kek, 16);
    aes128_ecb_decrypt(kek, src, src_kek, 16);
    aes128_ecb_decrypt(src_kek, key_seed, out, 16);
}

static void derive(keys_set *k, const sources *s)
{
    for (int g = 0; g < KEYS_GENERATIONS; g++) {
        if (!s->have_master[g])
            continue;
        if (!k->have_titlekek[g] && s->have_titlekek_src) {
            aes128_ecb_decrypt(s->master[g], s->titlekek_src, k->titlekek[g], 16);
            k->have_titlekek[g] = true;
        }
        if (!k->have_kaek[g] && s->have_kaek_src && s->have_kek_src && s->have_key_src) {
            generate_kek(s->kaek_src, s->master[g], s->kek_src, s->key_src, k->kaek[g]);
            k->have_kaek[g] = true;
        }
    }
    if (!k->have_header_key && s->have_master[0] && s->have_header_kek_src && s->have_header_key_src &&
        s->have_kek_src && s->have_key_src) {
        uint8_t header_kek[16];
        generate_kek(s->header_kek_src, s->master[0], s->kek_src, s->key_src, header_kek);
        aes128_ecb_decrypt(header_kek, s->header_key_src, k->header_key, 32);
        k->have_header_key = true;
    }
}

bool keys_load(keys_set *k, const char *path, char *msg, size_t cap)
{
    FILE *f = fs_open(path, "r");
    char line[512];
    sources *s;
    int g;

    if (!f) {
        snprintf(msg, cap, "can't open %s", path);
        return false;
    }
    s = calloc(1, sizeof *s);
    if (!s) {
        fclose(f);
        snprintf(msg, cap, "out of memory");
        return false;
    }
    while (fgets(line, sizeof line, f)) {
        char *name, *val;
        if (!split_line(line, &name, &val))
            continue;
        if (strcmp(name, "header_key") == 0)
            k->have_header_key = keys_parse_hex(val, k->header_key, 32);
        else if ((g = gen_suffix(name, "key_area_key_application_")) >= 0)
            k->have_kaek[g] = keys_parse_hex(val, k->kaek[g], 16);
        else if ((g = gen_suffix(name, "titlekek_")) >= 0)
            k->have_titlekek[g] = keys_parse_hex(val, k->titlekek[g], 16);
        else if ((g = gen_suffix(name, "master_key_")) >= 0)
            s->have_master[g] = keys_parse_hex(val, s->master[g], 16);
        else if (strcmp(name, "aes_kek_generation_source") == 0)
            s->have_kek_src = keys_parse_hex(val, s->kek_src, 16);
        else if (strcmp(name, "aes_key_generation_source") == 0)
            s->have_key_src = keys_parse_hex(val, s->key_src, 16);
        else if (strcmp(name, "key_area_key_application_source") == 0)
            s->have_kaek_src = keys_parse_hex(val, s->kaek_src, 16);
        else if (strcmp(name, "titlekek_source") == 0)
            s->have_titlekek_src = keys_parse_hex(val, s->titlekek_src, 16);
        else if (strcmp(name, "header_kek_source") == 0)
            s->have_header_kek_src = keys_parse_hex(val, s->header_kek_src, 16);
        else if (strcmp(name, "header_key_source") == 0)
            s->have_header_key_src = keys_parse_hex(val, s->header_key_src, 32);
    }
    fclose(f);
    derive(k, s);
    free(s);
    snprintf(k->path, sizeof k->path, "%s", path);
    if (!k->have_header_key) {
        snprintf(msg, cap, "%s has no header_key (and it can't be derived)", path);
        return false;
    }
    return true;
}

void keys_add_titlekey(keys_set *k, const uint8_t rights_id[16], const uint8_t key[16])
{
    for (int i = 0; i < k->titlekey_count; i++) {
        if (memcmp(k->titlekeys[i].rights_id, rights_id, 16) == 0) {
            memcpy(k->titlekeys[i].key, key, 16);
            return;
        }
    }
    if (k->titlekey_count >= KEYS_MAX_TITLEKEYS)
        return;
    memcpy(k->titlekeys[k->titlekey_count].rights_id, rights_id, 16);
    memcpy(k->titlekeys[k->titlekey_count].key, key, 16);
    k->titlekey_count++;
}

const uint8_t *keys_find_titlekey(const keys_set *k, const uint8_t rights_id[16])
{
    for (int i = 0; i < k->titlekey_count; i++)
        if (memcmp(k->titlekeys[i].rights_id, rights_id, 16) == 0)
            return k->titlekeys[i].key;
    return NULL;
}

bool keys_load_titlekeys(keys_set *k, const char *path)
{
    FILE *f = fs_open(path, "r");
    char line[512];
    if (!f)
        return false;
    while (fgets(line, sizeof line, f)) {
        char *name, *val;
        uint8_t rid[16], key[16];
        if (split_line(line, &name, &val) && keys_parse_hex(name, rid, 16) && keys_parse_hex(val, key, 16))
            keys_add_titlekey(k, rid, key);
    }
    fclose(f);
    return true;
}

bool keys_find_and_load(keys_set *k, const char *const *dirs, int ndirs, char *msg, size_t cap)
{
    static const char *const names[] = {"prod.keys", "keys.txt"};
    char path[PEN_PATH_MAX], dir[PEN_PATH_MAX];
    for (int d = 0; d < ndirs; d++) {
        if (!dirs[d] || !*dirs[d])
            continue;
        for (int n = 0; n < 2; n++) {
            if (!fs_join(path, dirs[d], names[n]) || !fs_is_file(path))
                continue;
            if (!keys_load(k, path, msg, cap))
                return false;
            if (fs_dirname(dir, path) && fs_join(path, dir, "title.keys") && fs_is_file(path))
                keys_load_titlekeys(k, path);
            LOGI(SUB_FILES, "keys: %s", k->path);
            return true;
        }
    }
    snprintf(msg, cap, "no prod.keys found: put your console's prod.keys in the games folder");
    return false;
}
