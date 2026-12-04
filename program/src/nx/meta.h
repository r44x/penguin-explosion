/* Small metadata formats: content meta (.cnmt), control data (control.nacp) and tickets (.tik). */
#ifndef PEN_NX_META_H
#define PEN_NX_META_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { CNMT_APPLICATION = 0x80, CNMT_PATCH = 0x81, CNMT_ADDON = 0x82, CNMT_DELTA = 0x83 };
enum { CONTENT_META = 0, CONTENT_PROGRAM = 1, CONTENT_DATA = 2, CONTENT_CONTROL = 3,
       CONTENT_HTML = 4, CONTENT_LEGAL = 5, CONTENT_DELTA = 6 };

#define CNMT_MAX_CONTENTS 32

typedef struct {
    uint8_t id[16];
    uint64_t size;
    uint8_t type;
    uint8_t id_offset;
} cnmt_content;

typedef struct {
    uint64_t title_id;
    uint32_t version;
    uint8_t type;
    uint64_t application_id;     /* the base game (for a patch), or title_id itself */
    uint32_t required_system_version;
    int content_count;
    cnmt_content contents[CNMT_MAX_CONTENTS];
} cnmt;

bool cnmt_parse(cnmt *c, const uint8_t *data, size_t n);
const char *cnmt_type_name(int type);

/* control.nacp */
#define NACP_LANGUAGES 16
typedef struct {
    char name[NACP_LANGUAGES][0x201];
    char publisher[NACP_LANGUAGES][0x101];
    char display_version[0x11];
    uint32_t supported_languages;     /* bit per language index */
} nacp;

bool nacp_parse(nacp *n, const uint8_t *data, size_t n_bytes);
/* The first non-empty name, preferring American English, then British English, then Japanese. */
const char *nacp_best_name(const nacp *n);
const char *nacp_language_name(int index);
/* The system language (nn::settings::Language) for a control.nacp language index, -1 if none. */
int nacp_language_setting(int index);

/* Tickets. Only common tickets carry a usable titlekey; personalized ones are tied to the console. */
typedef struct {
    uint8_t rights_id[16];
    uint8_t titlekey[16];
    bool personalized;
} ticket;

bool ticket_parse(ticket *t, const uint8_t *data, size_t n);

#endif
