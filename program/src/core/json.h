/* A small JSON reader (RFC 8259) for the files the program reads itself: overlay.json and
   recomplauncher.json. It builds a tree, keeps object keys in their order, and records where each
   value starts and ends in the text, so a tool can replace one value and keep the rest as written. */
#ifndef PEN_CORE_JSON_H
#define PEN_CORE_JSON_H

#include <stdbool.h>
#include <stddef.h>

typedef enum { JSON_NULL, JSON_FALSE, JSON_TRUE, JSON_NUMBER, JSON_STRING, JSON_ARRAY, JSON_OBJECT } json_type;

typedef struct json_value json_value;
struct json_value {
    json_type type;
    double number;
    char *string;            /* JSON_STRING: UTF-8, NUL-terminated */
    size_t count;            /* JSON_ARRAY / JSON_OBJECT: items */
    json_value *items;
    char **keys;             /* JSON_OBJECT: the key of each item */
    size_t start, end;       /* the value's bytes in the text: [start, end) */
    int line;                /* where it starts (1-based), for messages */
};

/* Parses text (len bytes). NULL on error, with "line N: what" in err. */
json_value *json_parse(const char *text, size_t len, char *err, size_t cap);
void json_free(json_value *v);

const json_value *json_get(const json_value *obj, const char *key);   /* NULL when absent */
const char *json_string(const json_value *obj, const char *key, const char *fallback);
double json_number(const json_value *obj, const char *key, double fallback);
bool json_bool(const json_value *obj, const char *key, bool fallback);

/* Appends s to out (cap bytes, NUL-terminated) as a JSON string literal, quotes included. */
void json_quote(char *out, size_t cap, const char *s);

#endif
