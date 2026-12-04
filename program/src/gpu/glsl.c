/* The game's GLSL 4.50 (written for NVN / glslc) adapted for desktop OpenGL 4.5:
   - #extension lines go (everything they enable is core in 4.50, and the NV-only ones don't exist);
   - separate textures and samplers (GL_NV_separate_texture_types) become combined samplers: the
     texture keeps its name and binding, the sampler declaration goes, and "sampler2D(tex, smp)"
     becomes "tex" (the game pairs each texture with the sampler of the same binding);
   - bindings move into a range per stage (OpenGL's binding points are shared by all stages). */
#include "gpu/glsl.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char *p;
    size_t len, cap;
} sbuf;

static void put(sbuf *b, const char *s, size_t n)
{
    if (b->len + n + 1 > b->cap) {
        size_t cap = (b->len + n + 1) * 2;
        char *np = realloc(b->p, cap);
        if (!np) return;
        b->p = np;
        b->cap = cap;
    }
    memcpy(b->p + b->len, s, n);
    b->len += n;
    b->p[b->len] = 0;
}

static void puts_(sbuf *b, const char *s) { put(b, s, strlen(s)); }

static bool is_ident(char c) { return isalnum((unsigned char)c) || c == '_'; }

static const char *skip_ws(const char *s)
{
    while (*s == ' ' || *s == '\t') s++;
    return s;
}

/* The combined sampler type for a separate texture type ("utexture2D" -> "usampler2D"), or NULL. */
static bool texture_type(const char *t, size_t n, char *out, size_t cap)
{
    const char *base = t;
    size_t prefix = 0;
    if (n > 0 && (t[0] == 'u' || t[0] == 'i')) prefix = 1;
    if (n < prefix + 7 || strncmp(base + prefix, "texture", 7) != 0)
        return false;
    snprintf(out, cap, "%.*ssampler%.*s", (int)prefix, t, (int)(n - prefix - 7), t + prefix + 7);
    return true;
}

static bool sampler_type(const char *t, size_t n)
{
    size_t prefix = (n > 0 && (t[0] == 'u' || t[0] == 'i')) ? 1 : 0;
    return n > prefix + 7 && strncmp(t + prefix, "sampler", 7) == 0;
}

/* Rewrites "binding = N" inside a layout(...) on this line to base + N. */
static void remap_binding(const char *line, size_t n, int base, sbuf *out)
{
    const char *b = NULL;
    for (size_t i = 0; i + 7 <= n; i++) {
        if (strncmp(line + i, "binding", 7) == 0 && (i == 0 || !is_ident(line[i - 1])) && !is_ident(line[i + 7])) {
            b = line + i;
            break;
        }
    }
    if (!b) {
        put(out, line, n);
        return;
    }
    {
        const char *p = skip_ws(b + 7), *num;
        char tmp[32];
        if (*p != '=') { put(out, line, n); return; }
        p = skip_ws(p + 1);
        num = p;
        while (isdigit((unsigned char)*p)) p++;
        if (p == num) { put(out, line, n); return; }
        put(out, line, (size_t)(num - line));
        snprintf(tmp, sizeof tmp, "%d", base + atoi(num));
        puts_(out, tmp);
        put(out, p, n - (size_t)(p - line));
    }
}

/* Replaces "samplerType(tex, smp)" by "tex" throughout. */
static char *drop_constructors(const char *src)
{
    sbuf out = {0};
    const char *s = src;
    while (*s) {
        if ((s == src || !is_ident(s[-1])) && is_ident(*s)) {
            const char *id = s;
            while (is_ident(*s)) s++;
            if (sampler_type(id, (size_t)(s - id))) {
                const char *p = skip_ws(s), *a, *ae, *bb;
                if (*p == '(') {
                    p = skip_ws(p + 1);
                    a = p;
                    while (is_ident(*p)) p++;
                    ae = p;
                    p = skip_ws(p);
                    if (ae > a && *p == ',') {
                        p = skip_ws(p + 1);
                        bb = p;
                        while (is_ident(*p)) p++;
                        if (p > bb) {
                            p = skip_ws(p);
                            if (*p == ')') {
                                put(&out, a, (size_t)(ae - a));
                                s = p + 1;
                                continue;
                            }
                        }
                    }
                }
            }
            put(&out, id, (size_t)(s - id));
            continue;
        }
        put(&out, s, 1);
        s++;
    }
    return out.p;
}

char *glsl_for_opengl(const char *src, int stage)
{
    sbuf out = {0};
    const char *line = src;
    int base = stage * GLSL_BINDINGS_PER_STAGE;
    char *result;
    while (*line) {
        const char *end = strchr(line, '\n');
        size_t n = end ? (size_t)(end - line) : strlen(line);
        const char *t = skip_ws(line);
        bool keep = true;
        if (strncmp(t, "#extension", 10) == 0) {
            keep = false;
        } else {
            const char *u = strstr(line, "uniform");
            if (u && u < line + n && strstr(line, "layout") && strstr(line, "layout") < u) {
                const char *ty = skip_ws(u + 7), *te = ty;
                char combined[64];
                while (is_ident(*te)) te++;
                if ((size_t)(te - ty) == 7 && strncmp(ty, "sampler", 7) == 0) {
                    keep = false;   /* a separate sampler: paired with the texture of the same binding */
                } else if ((size_t)(te - ty) == 13 && strncmp(ty, "samplerShadow", 13) == 0) {
                    keep = false;
                } else if (texture_type(ty, (size_t)(te - ty), combined, sizeof combined)) {
                    sbuf tmp = {0};
                    put(&tmp, line, (size_t)(ty - line));
                    puts_(&tmp, combined);
                    put(&tmp, te, n - (size_t)(te - line));
                    remap_binding(tmp.p, tmp.len, base, &out);
                    free(tmp.p);
                    keep = false;
                    puts_(&out, "\n");
                } else {
                    remap_binding(line, n, base, &out);   /* uniform blocks and combined samplers */
                    keep = false;
                    puts_(&out, "\n");
                }
            }
        }
        if (keep) {
            put(&out, line, n);
            puts_(&out, "\n");
        }
        line = end ? end + 1 : line + n;
    }
    if (!out.p) return NULL;
    result = drop_constructors(out.p);
    free(out.p);
    return result;
}
