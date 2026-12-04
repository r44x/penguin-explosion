#include "nx/meta.h"
#include "nx/storage.h"

#include <string.h>

const char *cnmt_type_name(int type)
{
    switch (type) {
    case CNMT_APPLICATION: return "Application";
    case CNMT_PATCH: return "Patch";
    case CNMT_ADDON: return "AddOnContent";
    case CNMT_DELTA: return "Delta";
    default: return "?";
    }
}

bool cnmt_parse(cnmt *c, const uint8_t *d, size_t n)
{
    uint16_t ext_size, count;
    size_t rec;
    memset(c, 0, sizeof *c);
    if (n < 0x20)
        return false;
    c->title_id = rd64(d);
    c->version = rd32(d + 8);
    c->type = d[0xC];
    ext_size = rd16(d + 0xE);
    count = rd16(d + 0x10);
    if ((size_t)0x20 + ext_size > n)
        return false;
    c->application_id = c->title_id;
    if (c->type == CNMT_APPLICATION && ext_size >= 0x10) {
        c->required_system_version = rd32(d + 0x28);
    } else if ((c->type == CNMT_PATCH || c->type == CNMT_ADDON) && ext_size >= 0x10) {
        c->application_id = rd64(d + 0x20);
        c->required_system_version = rd32(d + 0x28);
    }
    rec = 0x20 + (size_t)ext_size;
    for (int i = 0; i < count && c->content_count < CNMT_MAX_CONTENTS; i++, rec += 0x38) {
        cnmt_content *ct = &c->contents[c->content_count];
        if (rec + 0x38 > n)
            return false;
        memcpy(ct->id, d + rec + 0x20, 16);
        /* 5 size bytes + attributes on newer firmware, 6 size bytes before: the 6th is 0 either way */
        ct->size = rd32(d + rec + 0x30) | (uint64_t)d[rec + 0x34] << 32;
        ct->type = d[rec + 0x36];
        ct->id_offset = d[rec + 0x37];
        c->content_count++;
    }
    return true;
}

static void copy_str(char *dst, const uint8_t *src, size_t max)
{
    size_t k = 0;
    while (k < max && src[k])
        k++;
    memcpy(dst, src, k);
    dst[k] = 0;
}

bool nacp_parse(nacp *nc, const uint8_t *d, size_t n)
{
    memset(nc, 0, sizeof *nc);
    if (n < 0x3070)
        return false;
    for (int i = 0; i < NACP_LANGUAGES; i++) {
        copy_str(nc->name[i], d + i * 0x300, 0x200);
        copy_str(nc->publisher[i], d + i * 0x300 + 0x200, 0x100);
    }
    nc->supported_languages = rd32(d + 0x302C);
    copy_str(nc->display_version, d + 0x3060, 0x10);
    return true;
}

const char *nacp_best_name(const nacp *nc)
{
    static const int order[] = {0, 1, 2, 3, 9, 4, 5, 6, 7, 8, 10, 11, 12, 13, 14, 15};
    for (int i = 0; i < NACP_LANGUAGES; i++)
        if (nc->name[order[i]][0])
            return nc->name[order[i]];
    return "";
}

const char *nacp_language_name(int i)
{
    static const char *const names[NACP_LANGUAGES] = {
        "American English", "British English", "Japanese", "French", "German", "Latin American Spanish",
        "Spanish", "Italian", "Dutch", "Canadian French", "Portuguese", "Russian", "Korean",
        "Traditional Chinese", "Simplified Chinese", "Brazilian Portuguese"};
    return i >= 0 && i < NACP_LANGUAGES ? names[i] : "?";
}

int nacp_language_setting(int i)
{
    /* nacp order: American English, British English, Japanese, French, German, Latin American
       Spanish, Spanish, Italian, Dutch, Canadian French, Portuguese, Russian, Korean, Traditional
       Chinese, Simplified Chinese, Brazilian Portuguese; nn::settings::Language numbers them
       0 Japanese, 1 American English, 2 French, 3 German, 4 Italian, 5 Spanish, 6 Chinese, 7 Korean,
       8 Dutch, 9 Portuguese, 10 Russian, 11 Taiwanese, 12 British English, 13 Canadian French,
       14 Latin American Spanish, 15 Simplified Chinese, 16 Traditional Chinese, 17 Brazilian Portuguese. */
    static const int map[NACP_LANGUAGES] = {1, 12, 0, 2, 3, 14, 5, 4, 8, 13, 9, 10, 7, 16, 15, 17};
    return i >= 0 && i < NACP_LANGUAGES ? map[i] : -1;
}

bool ticket_parse(ticket *t, const uint8_t *d, size_t n)
{
    uint32_t sig;
    size_t data;
    memset(t, 0, sizeof *t);
    if (n < 4)
        return false;
    sig = rd32(d);
    switch (sig) {
    case 0x10000: case 0x10003: data = 4 + 0x200 + 0x3C; break;
    case 0x10001: case 0x10004: data = 4 + 0x100 + 0x3C; break;
    case 0x10002: case 0x10005: data = 4 + 0x3C + 0x40; break;
    default: return false;
    }
    if (data + 0x170 > n)
        return false;
    memcpy(t->titlekey, d + data + 0x40, 16);
    t->personalized = d[data + 0x141] != 0;
    memcpy(t->rights_id, d + data + 0x160, 16);
    return true;
}
