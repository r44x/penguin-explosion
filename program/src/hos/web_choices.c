/* The choices on an offline web page's address (web_choices.h): percent-decoding, base64 (RFC 4648,
   both alphabets), zlib (formats/inflate.c) and the little JSON (RFC 8259) the page carries. */
#include "hos/web_choices.h"

#include "formats/inflate.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_JSON (256 * 1024)

static int hex(int c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static int b64(int c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+' || c == '-') return 62;
    if (c == '/' || c == '_') return 63;
    return -1;
}

/* The query's bytes: percent escapes undone, then base64 decoded. Returns the size, or -1. */
static long query_bytes(const char *q, uint8_t *out, size_t cap)
{
    uint32_t acc = 0;
    int nbits = 0;
    size_t n = 0;
    for (; *q && *q != '#' && *q != '&'; q++) {
        int c = (unsigned char)*q, v;
        if (c == '%' && hex(q[1]) >= 0 && hex(q[2]) >= 0) {
            c = hex(q[1]) * 16 + hex(q[2]);
            q += 2;
        }
        if (c == '=') break;   /* padding: the end */
        if ((v = b64(c)) < 0) return -1;
        acc = acc << 6 | (uint32_t)v;
        nbits += 6;
        if (nbits >= 8) {
            nbits -= 8;
            if (n >= cap) return -1;
            out[n++] = (uint8_t)(acc >> nbits);
        }
    }
    return (long)n;
}

typedef struct {
    const char *p, *end;
} json;

static void ws(json *j)
{
    while (j->p < j->end && (*j->p == ' ' || *j->p == '\t' || *j->p == '\n' || *j->p == '\r')) j->p++;
}

static bool eat(json *j, char c)
{
    ws(j);
    if (j->p < j->end && *j->p == c) {
        j->p++;
        return true;
    }
    return false;
}

/* Appends a code point as UTF-8 if it fits whole (one byte stays free for the 0). */
static void put(char *out, size_t cap, size_t *n, uint32_t cp)
{
    char b[4];
    size_t k;
    if (cp < 0x80) b[0] = (char)cp, k = 1;
    else if (cp < 0x800) b[0] = (char)(0xC0 | cp >> 6), b[1] = (char)(0x80 | (cp & 63)), k = 2;
    else if (cp < 0x10000) b[0] = (char)(0xE0 | cp >> 12), b[1] = (char)(0x80 | (cp >> 6 & 63)), b[2] = (char)(0x80 | (cp & 63)), k = 3;
    else b[0] = (char)(0xF0 | cp >> 18), b[1] = (char)(0x80 | (cp >> 12 & 63)), b[2] = (char)(0x80 | (cp >> 6 & 63)), b[3] = (char)(0x80 | (cp & 63)), k = 4;
    if (*n + k < cap) {
        memcpy(out + *n, b, k);
        *n += k;
    }
}

static uint32_t hex4(json *j)
{
    uint32_t v = 0;
    if (j->end - j->p < 4) return 0xFFFFFFFFu;
    for (int i = 0; i < 4; i++) {
        int h = hex((unsigned char)j->p[i]);
        if (h < 0) return 0xFFFFFFFFu;
        v = v << 4 | (uint32_t)h;
    }
    j->p += 4;
    return v;
}

/* A JSON string into out (cut to cap; out may be NULL to skip it). The page puts the strings into
   HTML, so tags are taken out and the common entities turned back into characters. */
static bool string(json *j, char *out, size_t cap)
{
    char raw[1024];
    size_t n = 0, m = 0;
    bool tag = false;
    if (!eat(j, '"')) return false;
    while (j->p < j->end && *j->p != '"') {   /* the string's characters, cut at raw's size */
        uint32_t cp = (unsigned char)*j->p++;
        if (cp < 0x20) return false;
        if (cp == '\\') {
            if (j->p >= j->end) return false;
            switch (*j->p++) {
            case '"': cp = '"'; break;
            case '\\': cp = '\\'; break;
            case '/': cp = '/'; break;
            case 'b': cp = 8; break;
            case 'f': cp = 12; break;
            case 'n': cp = '\n'; break;
            case 'r': cp = '\r'; break;
            case 't': cp = '\t'; break;
            case 'u':
                if ((cp = hex4(j)) == 0xFFFFFFFFu) return false;
                if (cp >= 0xD800 && cp < 0xDC00 && j->end - j->p >= 6 && j->p[0] == '\\' && j->p[1] == 'u') {
                    json k = {j->p + 2, j->end};
                    uint32_t lo = hex4(&k);
                    if (lo >= 0xDC00 && lo < 0xE000) {
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        j->p = k.p;
                    }
                }
                break;
            default: return false;
            }
            put(raw, sizeof raw, &n, cp);
        } else if (n + 1 < sizeof raw) {
            raw[n++] = (char)cp;
        }
    }
    if (!eat(j, '"')) return false;
    raw[n] = 0;
    if (!out) return true;
    for (size_t i = 0; i < n; i++) {   /* tags out, entities in */
        static const struct { const char *name; char c; } ent[] = {
            {"&amp;", '&'}, {"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}, {"&#39;", '\''}, {"&nbsp;", ' '},
        };
        if (tag) {
            tag = raw[i] != '>';
            continue;
        }
        if (raw[i] == '<') {
            if (!strncmp(raw + i, "<br", 3) && m + 1 < cap) out[m++] = '\n';
            tag = true;
            continue;
        }
        if (raw[i] == '&') {
            size_t e = 0;
            for (; e < sizeof ent / sizeof ent[0]; e++) {
                size_t l = strlen(ent[e].name);
                if (!strncmp(raw + i, ent[e].name, l)) {
                    if (m + 1 < cap) out[m++] = ent[e].c;
                    i += l - 1;
                    break;
                }
            }
            if (e < sizeof ent / sizeof ent[0]) continue;
        }
        if (m + 1 >= cap) break;
        out[m++] = raw[i];
    }
    if (m) {   /* a character cut at the end: drop it whole */
        size_t k = m - 1, want;
        while (k && ((unsigned char)out[k] & 0xC0) == 0x80) k--;
        want = (unsigned char)out[k] >= 0xF0 ? 4 : (unsigned char)out[k] >= 0xE0 ? 3 : (unsigned char)out[k] >= 0xC0 ? 2 : 1;
        if (m - k < want) m = k;
    }
    out[m] = 0;
    return true;
}

bool web_choices_parse(const char *document, web_choices *out)
{
    const char *q = document ? strchr(document, '?') : NULL;
    uint8_t *packed = NULL, *text = NULL;
    long np, nt;
    json j;
    bool ok = false;
    memset(out, 0, sizeof *out);
    if (!q || !q[1]) return false;
    q++;
    if (!(packed = malloc(strlen(q))) || !(text = malloc(MAX_JSON))) goto done;
    if ((np = query_bytes(q, packed, strlen(q))) < 6) goto done;
    if ((nt = zlib_decompress(packed, (size_t)np, text, MAX_JSON)) < 0) goto done;
    j = (json){(const char *)text, (const char *)text + nt};
    if (!eat(&j, '[')) goto done;
    if (!eat(&j, ']')) {
        do {   /* each entry: [title, text, ...] */
            int i = out->count < WEB_CHOICES_MAX ? out->count : -1;
            if (!eat(&j, '[') || !string(&j, i >= 0 ? out->title[i] : NULL, sizeof out->title[0])) goto done;
            if (eat(&j, ',') && !string(&j, i >= 0 ? out->text[i] : NULL, sizeof out->text[0])) goto done;
            while (eat(&j, ','))   /* more strings: not shown */
                if (!string(&j, NULL, 0)) goto done;
            if (!eat(&j, ']')) goto done;
            if (i >= 0) out->count++;
        } while (eat(&j, ','));
        if (!eat(&j, ']')) goto done;
    }
    ws(&j);
    ok = j.p == j.end && out->count > 0;
done:
    if (!ok) memset(out, 0, sizeof *out);
    free(packed);
    free(text);
    return ok;
}

void web_choices_url(int i, char *out, size_t cap)
{
    snprintf(out, cap, "http://localhost/?id=%d", i);
}
