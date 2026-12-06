#include "core/json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *s;
    size_t len, pos;
    int line, depth;
    char *err;
    size_t cap;
    bool failed;
} parser;

static void fail(parser *p, const char *what)
{
    if (!p->failed && p->err && p->cap) snprintf(p->err, p->cap, "line %d: %s", p->line, what);
    p->failed = true;
}

static void skip_ws(parser *p)
{
    while (p->pos < p->len) {
        char c = p->s[p->pos];
        if (c == '\n') p->line++;
        else if (c != ' ' && c != '\t' && c != '\r') break;
        p->pos++;
    }
}

static bool parse_value(parser *p, json_value *v);

static void put_utf8(char *out, size_t *n, unsigned cp)
{
    if (cp < 0x80) out[(*n)++] = (char)cp;
    else if (cp < 0x800) { out[(*n)++] = (char)(0xC0 | cp >> 6); out[(*n)++] = (char)(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) {
        out[(*n)++] = (char)(0xE0 | cp >> 12);
        out[(*n)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[(*n)++] = (char)(0x80 | (cp & 0x3F));
    } else {
        out[(*n)++] = (char)(0xF0 | cp >> 18);
        out[(*n)++] = (char)(0x80 | ((cp >> 12) & 0x3F));
        out[(*n)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[(*n)++] = (char)(0x80 | (cp & 0x3F));
    }
}

static int hex4(parser *p, unsigned *out)
{
    unsigned v = 0;
    if (p->pos + 4 > p->len) return 0;
    for (int i = 0; i < 4; i++) {
        char c = p->s[p->pos++];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
        else return 0;
    }
    *out = v;
    return 1;
}

static char *parse_string(parser *p)
{
    size_t start = ++p->pos, n = 0;
    char *out;
    /* the decoded string is never longer than the escaped one */
    while (p->pos < p->len && p->s[p->pos] != '"') {
        if (p->s[p->pos] == '\\') p->pos++;
        else if ((unsigned char)p->s[p->pos] < 0x20) { fail(p, "control character in a string"); return NULL; }
        p->pos++;
    }
    if (p->pos >= p->len) { fail(p, "unterminated string"); return NULL; }
    out = malloc(p->pos - start + 1);
    if (!out) { fail(p, "out of memory"); return NULL; }
    p->pos = start;
    while (p->s[p->pos] != '"') {
        char c = p->s[p->pos++];
        if (c != '\\') { out[n++] = c; continue; }
        c = p->s[p->pos++];
        switch (c) {
        case '"': out[n++] = '"'; break;
        case '\\': out[n++] = '\\'; break;
        case '/': out[n++] = '/'; break;
        case 'b': out[n++] = '\b'; break;
        case 'f': out[n++] = '\f'; break;
        case 'n': out[n++] = '\n'; break;
        case 'r': out[n++] = '\r'; break;
        case 't': out[n++] = '\t'; break;
        case 'u': {
            unsigned cp, lo;
            if (!hex4(p, &cp)) { fail(p, "bad \\u escape"); free(out); return NULL; }
            if (cp >= 0xD800 && cp < 0xDC00 && p->pos + 6 <= p->len && p->s[p->pos] == '\\' && p->s[p->pos + 1] == 'u') {
                p->pos += 2;
                if (!hex4(p, &lo) || lo < 0xDC00 || lo > 0xDFFF) { fail(p, "bad surrogate pair"); free(out); return NULL; }
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
            }
            put_utf8(out, &n, cp);
            break;
        }
        default:
            fail(p, "bad escape in a string");
            free(out);
            return NULL;
        }
    }
    p->pos++;
    out[n] = 0;
    return out;
}

static bool add_item(parser *p, json_value *v, char *key, json_value *item)
{
    if (v->count % 8 == 0) {
        json_value *items = realloc(v->items, (v->count + 8) * sizeof *items);
        char **keys = v->type == JSON_OBJECT ? realloc(v->keys, (v->count + 8) * sizeof *keys) : NULL;
        if (!items || (v->type == JSON_OBJECT && !keys)) {
            if (items) v->items = items;
            if (keys) v->keys = keys;
            fail(p, "out of memory");
            return false;
        }
        v->items = items;
        if (keys) v->keys = keys;
    }
    v->items[v->count] = *item;
    if (v->type == JSON_OBJECT) v->keys[v->count] = key;
    v->count++;
    return true;
}

static bool parse_container(parser *p, json_value *v, bool object)
{
    char close = object ? '}' : ']';
    v->type = object ? JSON_OBJECT : JSON_ARRAY;
    if (++p->depth > 64) { fail(p, "nested too deeply"); return false; }
    p->pos++;
    skip_ws(p);
    if (p->pos < p->len && p->s[p->pos] == close) { p->pos++; p->depth--; return true; }
    for (;;) {
        json_value item;
        char *key = NULL;
        skip_ws(p);
        if (object) {
            if (p->pos >= p->len || p->s[p->pos] != '"') { fail(p, "expected a key in quotes"); return false; }
            key = parse_string(p);
            if (!key) return false;
            for (size_t i = 0; i < v->count; i++)
                if (strcmp(v->keys[i], key) == 0) { fail(p, "the same key twice in an object"); free(key); return false; }
            skip_ws(p);
            if (p->pos >= p->len || p->s[p->pos] != ':') { fail(p, "expected ':' after a key"); free(key); return false; }
            p->pos++;
        }
        memset(&item, 0, sizeof item);
        if (!parse_value(p, &item)) { free(key); json_free(&item); return false; }
        if (!add_item(p, v, key, &item)) { free(key); return false; }
        skip_ws(p);
        if (p->pos < p->len && p->s[p->pos] == ',') { p->pos++; continue; }
        if (p->pos < p->len && p->s[p->pos] == close) { p->pos++; break; }
        fail(p, object ? "expected ',' or '}'" : "expected ',' or ']'");
        return false;
    }
    p->depth--;
    return true;
}

static bool parse_value(parser *p, json_value *v)
{
    skip_ws(p);
    v->start = p->pos;
    v->line = p->line;
    if (p->pos >= p->len) { fail(p, "unexpected end"); return false; }
    switch (p->s[p->pos]) {
    case '{':
        if (!parse_container(p, v, true)) return false;
        break;
    case '[':
        if (!parse_container(p, v, false)) return false;
        break;
    case '"':
        v->type = JSON_STRING;
        v->string = parse_string(p);
        if (!v->string) return false;
        break;
    case 't':
    case 'f':
    case 'n': {
        static const char *const words[] = {"true", "false", "null"};
        static const json_type types[] = {JSON_TRUE, JSON_FALSE, JSON_NULL};
        int k = p->s[p->pos] == 't' ? 0 : p->s[p->pos] == 'f' ? 1 : 2;
        size_t n = strlen(words[k]);
        if (p->pos + n > p->len || memcmp(p->s + p->pos, words[k], n) != 0) { fail(p, "unknown word"); return false; }
        v->type = types[k];
        p->pos += n;
        break;
    }
    default: {
        char buf[64];
        size_t n = 0;
        char *end;
        while (p->pos + n < p->len && n < sizeof buf - 1 && strchr("+-0123456789.eE", p->s[p->pos + n])) {
            buf[n] = p->s[p->pos + n];
            n++;
        }
        buf[n] = 0;
        if (n == 0 || buf[0] == '+') { fail(p, "unexpected character"); return false; }
        v->type = JSON_NUMBER;
        v->number = strtod(buf, &end);
        if (*end) { fail(p, "bad number"); return false; }
        p->pos += n;
        break;
    }
    }
    v->end = p->pos;
    return true;
}

json_value *json_parse(const char *text, size_t len, char *err, size_t cap)
{
    parser p = {text, len, 0, 1, 0, err, cap, false};
    json_value *v = calloc(1, sizeof *v);
    if (!v) return NULL;
    if (len >= 3 && memcmp(text, "\xEF\xBB\xBF", 3) == 0) p.pos = 3;   /* a UTF-8 byte order mark */
    if (parse_value(&p, v)) {
        skip_ws(&p);
        if (p.pos == p.len) return v;
        fail(&p, "text after the end");
    }
    json_free(v);
    free(v);
    return NULL;
}

void json_free(json_value *v)
{
    if (!v) return;
    for (size_t i = 0; i < v->count; i++) {
        json_free(&v->items[i]);
        if (v->keys) free(v->keys[i]);
    }
    free(v->items);
    free(v->keys);
    free(v->string);
    memset(v, 0, sizeof *v);
}

const json_value *json_get(const json_value *obj, const char *key)
{
    if (!obj || obj->type != JSON_OBJECT) return NULL;
    for (size_t i = 0; i < obj->count; i++)
        if (strcmp(obj->keys[i], key) == 0) return &obj->items[i];
    return NULL;
}

const char *json_string(const json_value *obj, const char *key, const char *fallback)
{
    const json_value *v = json_get(obj, key);
    return v && v->type == JSON_STRING ? v->string : fallback;
}

double json_number(const json_value *obj, const char *key, double fallback)
{
    const json_value *v = json_get(obj, key);
    return v && v->type == JSON_NUMBER ? v->number : fallback;
}

bool json_bool(const json_value *obj, const char *key, bool fallback)
{
    const json_value *v = json_get(obj, key);
    return v && (v->type == JSON_TRUE || v->type == JSON_FALSE) ? v->type == JSON_TRUE : fallback;
}

void json_quote(char *out, size_t cap, const char *s)
{
    size_t n = strlen(out);
    if (n + 1 >= cap) return;
    out[n++] = '"';
    for (; *s && n + 8 < cap; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { out[n++] = '\\'; out[n++] = (char)c; }
        else if (c == '\n') { out[n++] = '\\'; out[n++] = 'n'; }
        else if (c < 0x20) n += (size_t)snprintf(out + n, cap - n, "\\u%04x", c);
        else out[n++] = (char)c;
    }
    if (n + 1 < cap) out[n++] = '"';
    out[n] = 0;
}
