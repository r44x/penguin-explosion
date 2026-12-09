/* Maxwell -> GLSL. Registers become uint variables (floats travel as bits), predicates bools,
   constant buffers uvec4 arrays, attributes vec4 in/outs by location. Control flow: when the
   program branches, it becomes a loop around a switch on the instruction address, with the
   SSY/SYNC and PBK/BRK reconvergence stacks kept in arrays; straight-line programs stay flat.

   Facts used (from the games' compiled shaders, see DESIGN.md "Maxwell shaders"):
   - c[1] is glslc's constant pool (in the code after the instructions); c[2] is NVN's driver
     buffer, whose 0x168 + 8i / 0x568 + 8i words are the handles of texture / sampler binding i;
     c[3 + b] is the game's uniform buffer binding b.
   - Attributes: a[0x70..0x7C] position, a[0x80 + 16i + 4c] generic attribute i component c.
     Pixel shaders read perspective inputs as attribute / w (and a[0x7C] as 1/w), as the hardware
     does; vertex shaders read and write attributes directly. */
#include "gpu/maxwell_glsl.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEX_HANDLE_BASE 0x168u
#define SMP_HANDLE_BASE 0x568u
#define BINDINGS_PER_STAGE 16
#define MAX_TEX 32

typedef struct {
    char *p;
    size_t len, cap;
} sb;

static void sbf(sb *b, const char *fmt, ...)
{
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (b->len + (size_t)n + 1 > b->cap) {
        size_t cap = (b->len + (size_t)n + 1) * 2 + 256;
        char *np = realloc(b->p, cap);
        if (!np) return;
        b->p = np;
        b->cap = cap;
    }
    va_start(ap, fmt);
    vsnprintf(b->p + b->len, (size_t)n + 1, fmt, ap);
    va_end(ap);
    b->len += (size_t)n;
}

typedef struct {
    const mx_program *p;
    const mx_extra *x;
    sb body;
    bool reg[256], pred[8];
    uint32_t cbufs;               /* bit s: c[s] used (s >= 3) */
    int tex_dim[MAX_TEX];         /* 0 unused, else 1/2/3, 4 cube; +8 array; +16 shadow; +32 integer result */
    bool in_used[32], out_used[32];
    bool flat_in[32];
    int handle_tex[256], handle_smp[256];
    bool branches;
    bool *target;                 /* instruction indices that are branch targets */
    char err[200];
} gen;

/* ---- operands ---- */

static const char *R(gen *g, uint32_t r, char *buf, size_t cap)
{
    if (r == 255) return "0u";
    g->reg[r] = true;
    snprintf(buf, cap, "r%u", r);
    return buf;
}

static void cbuf_expr(gen *g, uint32_t slot, uint32_t off, char *out, size_t cap)
{
    if (slot == 1) {
        uint32_t w = off / 4;
        uint32_t v = g->x && w < g->x->const_pool_words ? g->x->const_pool[w] : 0;
        snprintf(out, cap, "0x%08Xu", v);
    } else if (slot >= 3) {
        static const char comp[4] = {'x', 'y', 'z', 'w'};
        g->cbufs |= 1u << slot;
        snprintf(out, cap, "cb%u.d[%u].%c", slot, off / 16, comp[(off / 4) % 4]);
    } else {
        snprintf(out, cap, "0u /* c[%u][0x%X] */", slot, off);
    }
}

/* The second operand as uint bits, by form; immediate kind: 'f' float (20 high bits), 'i' signed int. */
static void operand_b(gen *g, uint64_t i, mx_op op, char kind, char *out, size_t cap)
{
    const char *n = mx_name(op);
    size_t l = strlen(n);
    char tmp[16];
    if ((l > 2 && strcmp(n + l - 2, "_c") == 0) || (l > 3 && strcmp(n + l - 3, "_cr") == 0)) {
        cbuf_expr(g, mx_bits(i, 34, 5), mx_bits(i, 20, 14) * 4, out, cap);
    } else if (l > 2 && strcmp(n + l - 2, "_i") == 0) {
        uint32_t imm = mx_bits(i, 20, 19) | (mx_bit(i, 56) ? 0x80000u : 0);
        if (kind == 'f') snprintf(out, cap, "0x%08Xu", imm << 12);
        else snprintf(out, cap, "uint(%d)", (int)(imm << 12) >> 12);
    } else if (l > 3 && strcmp(n + l - 3, "_rc") == 0) {
        snprintf(out, cap, "%s", R(g, mx_bits(i, 39, 8), tmp, sizeof tmp));
    } else {
        snprintf(out, cap, "%s", R(g, mx_bits(i, 20, 8), tmp, sizeof tmp));
    }
}

static void fexpr(char *out, size_t cap, const char *bits, bool abs_, bool neg)
{
    char t[200];
    snprintf(t, sizeof t, "uintBitsToFloat(%s)", bits);
    if (abs_) {
        char t2[220];
        snprintf(t2, sizeof t2, "abs(%s)", t);
        snprintf(t, sizeof t, "%s", t2);
    }
    if (neg) snprintf(out, cap, "(-%s)", t);
    else snprintf(out, cap, "%s", t);
}

static void store_f(gen *g, uint32_t rd, const char *expr, bool sat)
{
    char d[16];
    if (rd == 255) return;
    R(g, rd, d, sizeof d);
    if (sat) sbf(&g->body, "    %s = floatBitsToUint(clamp(%s, 0.0, 1.0));\n", d, expr);
    else sbf(&g->body, "    %s = floatBitsToUint(%s);\n", d, expr);
}

static void store_u(gen *g, uint32_t rd, const char *expr)
{
    char d[16];
    if (rd == 255) return;
    R(g, rd, d, sizeof d);
    sbf(&g->body, "    %s = %s;\n", d, expr);
}

static const char *pred_name(gen *g, uint32_t p, char *buf, size_t cap)
{
    if (p == 7) return "true";
    g->pred[p] = true;
    snprintf(buf, cap, "p%u", p);
    return buf;
}

static void pred_expr(gen *g, uint32_t p, bool neg, char *out, size_t cap)
{
    char b[8];
    const char *n = pred_name(g, p, b, sizeof b);
    snprintf(out, cap, neg ? "!%s" : "%s", n);
}

static const char *bop(uint32_t op) { return op == 0 ? "&&" : op == 1 ? "||" : "!="; }

/* Float comparison (FSETP / FSET / FCMP condition codes). */
static void fcmp(char *out, size_t cap, uint32_t cmp, const char *a, const char *b)
{
    static const char *const ops[16] = {"false", "<", "==", "<=", ">", "!=", ">=", "num", "nan", "<", "==", "<=", ">", "!=", ">=", "true"};
    if (cmp == 0) snprintf(out, cap, "false");
    else if (cmp == 15) snprintf(out, cap, "true");
    else if (cmp == 7) snprintf(out, cap, "(!isnan(%s) && !isnan(%s))", a, b);
    else if (cmp == 8) snprintf(out, cap, "(isnan(%s) || isnan(%s))", a, b);
    else if (cmp < 7) snprintf(out, cap, "(%s %s %s)", a, ops[cmp], b);
    else snprintf(out, cap, "((%s %s %s) || isnan(%s) || isnan(%s))", a, ops[cmp], b, a, b);
}

static void icmp(char *out, size_t cap, uint32_t cmp, bool sign, const char *a, const char *b)
{
    static const char *const ops[8] = {"false", "<", "==", "<=", ">", "!=", ">=", "true"};
    if (cmp == 0 || cmp == 7) snprintf(out, cap, "%s", ops[cmp]);
    else if (sign) snprintf(out, cap, "(int(%s) %s int(%s))", a, ops[cmp], b);
    else snprintf(out, cap, "(%s %s %s)", a, ops[cmp], b);
}

/* ---- attributes ---- */

static void attr_read(gen *g, uint32_t addr, char *out, size_t cap)
{
    static const char comp[4] = {'x', 'y', 'z', 'w'};
    int stage = g->p->stage;
    if (addr >= 0x80 && addr < 0x280) {
        uint32_t i = (addr - 0x80) / 16, c = (addr / 4) % 4;
        g->in_used[i] = true;
        if (stage == 1 && !g->flat_in[i])
            snprintf(out, cap, "floatBitsToUint(in_attr%u.%c * gl_FragCoord.w)", i, comp[c]);
        else
            snprintf(out, cap, "floatBitsToUint(in_attr%u.%c)", i, comp[c]);
    } else if (addr >= 0x70 && addr < 0x80 && stage == 1) {
        snprintf(out, cap, "floatBitsToUint(gl_FragCoord.%c)", comp[(addr / 4) % 4]);
    } else if (addr == 0x2F8 && stage == 0) {
        snprintf(out, cap, "uint(gl_InstanceID)");
    } else if (addr == 0x2FC && stage == 0) {
        snprintf(out, cap, "uint(gl_VertexID)");
    } else if (addr == 0x3FC && stage == 1) {
        snprintf(out, cap, "(gl_FrontFacing ? 0xFFFFFFFFu : 0u)");
    } else {
        snprintf(out, cap, "0u /* a[0x%X] */", addr);
    }
}

static void attr_write(gen *g, uint32_t addr, const char *value)
{
    static const char comp[4] = {'x', 'y', 'z', 'w'};
    if (addr >= 0x80 && addr < 0x280) {
        uint32_t i = (addr - 0x80) / 16;
        g->out_used[i] = true;
        sbf(&g->body, "    out_attr%u.%c = uintBitsToFloat(%s);\n", i, comp[(addr / 4) % 4], value);
    } else if (addr >= 0x70 && addr < 0x80) {
        sbf(&g->body, "    gl_Position.%c = uintBitsToFloat(%s);\n", comp[(addr / 4) % 4], value);
    } else if (addr == 0x6C) {
        sbf(&g->body, "    gl_PointSize = uintBitsToFloat(%s);\n", value);
    } else {
        sbf(&g->body, "    /* a[0x%X] = %s */\n", addr, value);
    }
}

/* ---- the fragment outputs at EXIT: colour targets from R0 up, as the SPH's output map says ---- */

static void emit_outputs(gen *g)
{
    static const char comp[4] = {'x', 'y', 'z', 'w'};
    uint32_t omap = g->p->sph[18], reg = 0;
    char b[16];
    if (g->p->stage != 1) return;
    for (uint32_t t = 0; t < 8; t++)
        for (uint32_t c = 0; c < 4; c++)
            if (omap >> (t * 4 + c) & 1)
                sbf(&g->body, "    o_color%u.%c = uintBitsToFloat(%s);\n", t, comp[c], R(g, reg++, b, sizeof b));
    if (g->p->sph[19] & 2)
        sbf(&g->body, "    gl_FragDepth = uintBitsToFloat(%s);\n", R(g, reg + 1, b, sizeof b));
}

/* ---- textures ---- */

static void emit_tex(gen *g, uint64_t i, mx_op op)
{
    static const char comp[4] = {'x', 'y', 'z', 'w'};
    uint32_t rd = mx_bits(i, 0, 8), ra = mx_bits(i, 8, 8), rb = mx_bits(i, 20, 8);
    uint32_t type = mx_bits(i, 29, 2), mask = mx_bits(i, 31, 4);
    uint32_t blod = op == MX_TEX_B ? mx_bits(i, 37, 3) : mx_bits(i, 55, 3);
    bool aoffi = op == MX_TEX_B ? mx_bit(i, 36) : mx_bit(i, 54);
    bool array = mx_bit(i, 28), dc = mx_bit(i, 50);
    uint32_t extra = op == MX_TEX_B ? rb + 1 : rb, offset_reg = 255, lod_reg = 255;
    int dims = type == 0 ? 1 : type == 1 ? 2 : 3, slot;
    char coords[400] = "", a[16], lodexpr[64] = "";
    uint32_t next = ra;
    if (op != MX_TEX_B && op != MX_TEX) {
        snprintf(g->err, sizeof g->err, "%s isn't translated yet", mx_name(op));
        return;
    }
    if (op == MX_TEX_B) {
        if (rb == 255 || g->handle_tex[rb] < 0) {
            snprintf(g->err, sizeof g->err, "bindless texture handle in R%u has no known binding", rb);
            return;
        }
        slot = (int)(((uint32_t)g->handle_tex[rb] - TEX_HANDLE_BASE) / 8);
    } else {
        slot = (int)mx_bits(i, 36, 13);
    }
    if (slot < 0 || slot >= MAX_TEX) {
        snprintf(g->err, sizeof g->err, "texture binding %d is out of range", slot);
        return;
    }
    {
        int code = (type == 3 ? 4 : dims) + (array ? 8 : 0) + (dc ? 16 : 0);
        g->tex_dim[slot] = code;
    }
    /* the registers after the handle (TEX.B) or in Rb (TEX): offsets, then the LOD or bias */
    if (aoffi) offset_reg = extra++;
    if (blod == 2 || blod == 3) lod_reg = extra++;
    /* coordinates: [array index] x [y [z]] [depth reference] */
    {
        char parts[6][160];
        int n = 0, ncoord = type == 3 ? 3 : dims;
        uint32_t layer = 0;
        if (array) layer = next++;
        for (int k = 0; k < ncoord; k++) {
            if (aoffi && k < 3 && type != 3) {
                /* packed signed 4-bit texel offsets, applied as a coordinate shift */
                char o[16];
                snprintf(parts[n++], sizeof parts[0] + 0, "uintBitsToFloat(%s)", R(g, next++, a, sizeof a));
                R(g, offset_reg, o, sizeof o);
                {
                    char shifted[96];
                    snprintf(shifted, sizeof shifted, "(%s + float(bitfieldExtract(int(%s), %d, 4)) / float(textureSize(tex%d, 0)%s))",
                             parts[n - 1], o, k * 4, slot, dims == 1 ? "" : k == 0 ? ".x" : k == 1 ? ".y" : ".z");
                    snprintf(parts[n - 1], sizeof parts[0], "%s", shifted);
                }
            } else {
                snprintf(parts[n++], sizeof parts[0], "uintBitsToFloat(%s)", R(g, next++, a, sizeof a));
            }
        }
        if (array) snprintf(parts[n++], sizeof parts[0], "float(%s)", R(g, layer, a, sizeof a));
        if (dc) snprintf(parts[n++], sizeof parts[0], "uintBitsToFloat(%s)", R(g, extra++, a, sizeof a));
        if (n == 1) snprintf(coords, sizeof coords, "%s", parts[0]);
        else {
            size_t len = (size_t)snprintf(coords, sizeof coords, "vec%d(", n);
            for (int k = 0; k < n && len < sizeof coords; k++) {
                /* parts are short; a vecN that didn't fit is cut, as before, without strncat (GCC flags it) */
                int w = snprintf(coords + len, sizeof coords - len, "%s%s", parts[k], k + 1 < n ? ", " : ")");
                if (w < 0) break;
                len += (size_t)w;
            }
        }
    }
    /* LOD: 0 none, 1 zero, 2 bias (next register), 3 explicit (next register) */
    if (blod == 1) snprintf(lodexpr, sizeof lodexpr, "0.0");
    else if (lod_reg != 255)
        snprintf(lodexpr, sizeof lodexpr, "uintBitsToFloat(%s)", R(g, lod_reg, a, sizeof a));
    sbf(&g->body, "    {\n        vec4 t = %s(tex%d, %s%s%s);\n", blod == 1 || blod == 3 ? "textureLod" : "texture", slot, coords,
        lodexpr[0] ? ", " : "", lodexpr);
    if (dc) sbf(&g->body, "        t = vec4(t.x);\n");
    {
        uint32_t out = rd;
        for (uint32_t c = 0; c < 4; c++)
            if (mask >> c & 1) {
                if (out != 255) sbf(&g->body, "        %s = floatBitsToUint(t.%c);\n", R(g, out, a, sizeof a), comp[c]);
                out = out == 255 ? 255 : out + 1;
            }
    }
    sbf(&g->body, "    }\n");
}

/* ---- one instruction ---- */

static void emit(gen *g, size_t idx)
{
    uint64_t i = g->p->insn[idx];
    mx_op op = mx_decode(i);
    uint32_t rd = mx_bits(i, 0, 8), ra = mx_bits(i, 8, 8);
    char A[64], B[160], C[160], fa[200], fb[200], fc[200], e[600], t[16];
    bool guarded = mx_bits(i, 16, 4) != 7;
    bool tracked = false;
    if (guarded) {
        char pe[16];
        pred_expr(g, mx_bits(i, 16, 3), mx_bit(i, 19), pe, sizeof pe);
        sbf(&g->body, "  if (%s) {\n", pe);
    }
    snprintf(A, sizeof A, "%s", R(g, ra, t, sizeof t));
    switch (op) {
    case MX_NOP: case MX_DEPBAR: case MX_BAR: case MX_MEMBAR: case MX_SYNC: case MX_BRK: case MX_SSY: case MX_PBK:
    case MX_BRA: case MX_EXIT: case MX_KIL: case MX_CAL: case MX_RET: case MX_PCNT: case MX_CONT:
        /* control flow is handled by the caller */
        break;
    case MX_MOV_r: case MX_MOV_c: case MX_MOV_i:
        if (op == MX_MOV_c && mx_bits(i, 34, 5) == 2) {   /* a texture/sampler handle from NVN's driver buffer */
            uint32_t off = mx_bits(i, 20, 14) * 4;
            if (rd != 255) {
                g->handle_tex[rd] = off >= TEX_HANDLE_BASE && off < SMP_HANDLE_BASE ? (int)off : -1;
                g->handle_smp[rd] = off >= SMP_HANDLE_BASE ? (int)off : -1;
            }
            tracked = true;
            store_u(g, rd, "0u");
            break;
        }
        operand_b(g, i, op, 'i', B, sizeof B);
        store_u(g, rd, B);
        if (op == MX_MOV_r && rd != 255) {   /* a copied texture handle stays a handle */
            uint32_t rs = mx_bits(i, 20, 8);
            g->handle_tex[rd] = rs != 255 ? g->handle_tex[rs] : -1;
            g->handle_smp[rd] = rs != 255 ? g->handle_smp[rs] : -1;
            tracked = true;
        }
        break;
    case MX_MOV32I:
        snprintf(B, sizeof B, "0x%08Xu", mx_bits(i, 20, 32));
        store_u(g, rd, B);
        break;
    case MX_FADD_r: case MX_FADD_c: case MX_FADD_i:
        operand_b(g, i, op, 'f', B, sizeof B);
        fexpr(fa, sizeof fa, A, mx_bit(i, 46), mx_bit(i, 48));
        fexpr(fb, sizeof fb, B, mx_bit(i, 49), mx_bit(i, 45));
        snprintf(e, sizeof e, "%s + %s", fa, fb);
        store_f(g, rd, e, mx_bit(i, 50));
        break;
    case MX_FADD32I:
        snprintf(B, sizeof B, "0x%08Xu", mx_bits(i, 20, 32));
        fexpr(fa, sizeof fa, A, mx_bit(i, 54), mx_bit(i, 56));
        fexpr(fb, sizeof fb, B, mx_bit(i, 57), mx_bit(i, 53));
        snprintf(e, sizeof e, "%s + %s", fa, fb);
        store_f(g, rd, e, false);
        break;
    case MX_FMUL_r: case MX_FMUL_c: case MX_FMUL_i: {
        static const char *const scales[8] = {"", " * 0.5", " * 0.25", " * 0.125", " * 8.0", " * 4.0", " * 2.0", ""};
        operand_b(g, i, op, 'f', B, sizeof B);
        fexpr(fa, sizeof fa, A, false, false);
        fexpr(fb, sizeof fb, B, false, mx_bit(i, 48));
        snprintf(e, sizeof e, "%s * %s%s", fa, fb, scales[mx_bits(i, 41, 3)]);
        store_f(g, rd, e, mx_bit(i, 50));
        break;
    }
    case MX_FMUL32I:
        snprintf(B, sizeof B, "0x%08Xu", mx_bits(i, 20, 32));
        fexpr(fa, sizeof fa, A, false, false);
        fexpr(fb, sizeof fb, B, false, false);
        snprintf(e, sizeof e, "%s * %s", fa, fb);
        store_f(g, rd, e, mx_bit(i, 55));
        break;
    case MX_FFMA_r: case MX_FFMA_rc: case MX_FFMA_cr: case MX_FFMA_i:
        if (op == MX_FFMA_rc) {
            snprintf(B, sizeof B, "%s", R(g, mx_bits(i, 39, 8), t, sizeof t));
            cbuf_expr(g, mx_bits(i, 34, 5), mx_bits(i, 20, 14) * 4, C, sizeof C);
        } else {
            operand_b(g, i, op, 'f', B, sizeof B);
            snprintf(C, sizeof C, "%s", R(g, mx_bits(i, 39, 8), t, sizeof t));
        }
        fexpr(fa, sizeof fa, A, false, false);
        fexpr(fb, sizeof fb, B, false, mx_bit(i, 48));
        fexpr(fc, sizeof fc, C, false, mx_bit(i, 49));
        snprintf(e, sizeof e, "fma(%s, %s, %s)", fa, fb, fc);
        store_f(g, rd, e, mx_bit(i, 50));
        break;
    case MX_FFMA32I: {
        char cd[16];
        snprintf(B, sizeof B, "0x%08Xu", mx_bits(i, 20, 32));
        fexpr(fa, sizeof fa, A, false, mx_bit(i, 56));
        fexpr(fb, sizeof fb, B, false, false);
        fexpr(fc, sizeof fc, R(g, rd, cd, sizeof cd), false, mx_bit(i, 57));
        snprintf(e, sizeof e, "fma(%s, %s, %s)", fa, fb, fc);
        store_f(g, rd, e, mx_bit(i, 55));
        break;
    }
    case MX_FMNMX_r: case MX_FMNMX_c: case MX_FMNMX_i: {
        char pe[16];
        operand_b(g, i, op, 'f', B, sizeof B);
        fexpr(fa, sizeof fa, A, mx_bit(i, 46), mx_bit(i, 48));
        fexpr(fb, sizeof fb, B, mx_bit(i, 49), mx_bit(i, 45));
        pred_expr(g, mx_bits(i, 39, 3), mx_bit(i, 42), pe, sizeof pe);
        snprintf(e, sizeof e, "(%s ? min(%s, %s) : max(%s, %s))", pe, fa, fb, fa, fb);
        store_f(g, rd, e, false);
        break;
    }
    case MX_MUFU: {
        static const char *const fns[9] = {"cos", "sin", "exp2", "log2", "1.0 / ", "inversesqrt", "1.0 / ", "inversesqrt", "sqrt"};
        uint32_t f = mx_bits(i, 20, 4);
        if (f > 8) { snprintf(g->err, sizeof g->err, "MUFU function %u", f); break; }
        fexpr(fa, sizeof fa, A, mx_bit(i, 46), mx_bit(i, 48));
        snprintf(e, sizeof e, "%s(%s)", fns[f], fa);
        store_f(g, rd, e, mx_bit(i, 50));
        break;
    }
    case MX_RRO_r: case MX_RRO_c: case MX_RRO_i:   /* range reduction before MUFU: an identity here */
        operand_b(g, i, op, 'f', B, sizeof B);
        fexpr(fb, sizeof fb, B, mx_bit(i, 49), mx_bit(i, 45));
        store_f(g, rd, fb, false);
        break;
    case MX_FSETP_r: case MX_FSETP_c: case MX_FSETP_i: {
        char cmpx[600], pc[16], r1[700], r2[700];
        operand_b(g, i, op, 'f', B, sizeof B);
        fexpr(fa, sizeof fa, A, mx_bit(i, 7), mx_bit(i, 43));
        fexpr(fb, sizeof fb, B, mx_bit(i, 44), mx_bit(i, 6));
        fcmp(cmpx, sizeof cmpx, mx_bits(i, 48, 4), fa, fb);
        pred_expr(g, mx_bits(i, 39, 3), mx_bit(i, 42), pc, sizeof pc);
        snprintf(r1, sizeof r1, "(%s %s %s)", cmpx, bop(mx_bits(i, 45, 2)), pc);
        snprintf(r2, sizeof r2, "(!%s %s %s)", cmpx, bop(mx_bits(i, 45, 2)), pc);
        sbf(&g->body, "    {\n        bool a_ = %s, b_ = %s;\n", r1, r2);
        if (mx_bits(i, 3, 3) != 7) sbf(&g->body, "        %s = a_;\n", pred_name(g, mx_bits(i, 3, 3), t, sizeof t));
        if (mx_bits(i, 0, 3) != 7) sbf(&g->body, "        %s = b_;\n", pred_name(g, mx_bits(i, 0, 3), t, sizeof t));
        sbf(&g->body, "    }\n");
        break;
    }
    case MX_ISETP_r: case MX_ISETP_c: case MX_ISETP_i: {
        char cmpx[400], pc[16], r1[500], r2[500];
        operand_b(g, i, op, 'i', B, sizeof B);
        icmp(cmpx, sizeof cmpx, mx_bits(i, 49, 3), mx_bit(i, 48), A, B);
        pred_expr(g, mx_bits(i, 39, 3), mx_bit(i, 42), pc, sizeof pc);
        snprintf(r1, sizeof r1, "(%s %s %s)", cmpx, bop(mx_bits(i, 45, 2)), pc);
        snprintf(r2, sizeof r2, "(!%s %s %s)", cmpx, bop(mx_bits(i, 45, 2)), pc);
        sbf(&g->body, "    {\n        bool a_ = %s, b_ = %s;\n", r1, r2);
        if (mx_bits(i, 3, 3) != 7) sbf(&g->body, "        %s = a_;\n", pred_name(g, mx_bits(i, 3, 3), t, sizeof t));
        if (mx_bits(i, 0, 3) != 7) sbf(&g->body, "        %s = b_;\n", pred_name(g, mx_bits(i, 0, 3), t, sizeof t));
        sbf(&g->body, "    }\n");
        break;
    }
    case MX_PSETP: {
        char pa[16], pb[16], pc[16], ab[64];
        pred_expr(g, mx_bits(i, 12, 3), mx_bit(i, 15), pa, sizeof pa);
        pred_expr(g, mx_bits(i, 29, 3), mx_bit(i, 32), pb, sizeof pb);
        pred_expr(g, mx_bits(i, 39, 3), mx_bit(i, 42), pc, sizeof pc);
        snprintf(ab, sizeof ab, "(%s %s %s)", pa, bop(mx_bits(i, 24, 2)), pb);
        sbf(&g->body, "    {\n        bool a_ = (%s %s %s), b_ = (!%s %s %s);\n", ab, bop(mx_bits(i, 45, 2)), pc, ab,
            bop(mx_bits(i, 45, 2)), pc);
        if (mx_bits(i, 3, 3) != 7) sbf(&g->body, "        %s = a_;\n", pred_name(g, mx_bits(i, 3, 3), t, sizeof t));
        if (mx_bits(i, 0, 3) != 7) sbf(&g->body, "        %s = b_;\n", pred_name(g, mx_bits(i, 0, 3), t, sizeof t));
        sbf(&g->body, "    }\n");
        break;
    }
    case MX_FSET_r: case MX_FSET_c: case MX_FSET_i: {
        char cmpx[600], pc[16];
        operand_b(g, i, op, 'f', B, sizeof B);
        fexpr(fa, sizeof fa, A, mx_bit(i, 54), mx_bit(i, 43));
        fexpr(fb, sizeof fb, B, mx_bit(i, 44), mx_bit(i, 53));
        fcmp(cmpx, sizeof cmpx, mx_bits(i, 48, 4), fa, fb);
        pred_expr(g, mx_bits(i, 39, 3), mx_bit(i, 42), pc, sizeof pc);
        snprintf(e, sizeof e, "((%s %s %s) ? %s : 0u)", cmpx, bop(mx_bits(i, 45, 2)), pc, mx_bit(i, 52) ? "0x3F800000u" : "0xFFFFFFFFu");
        store_u(g, rd, e);
        break;
    }
    case MX_FCMP_r: case MX_FCMP_rc: case MX_FCMP_cr: case MX_FCMP_i: {
        char cmpx[400];
        if (op == MX_FCMP_rc) {
            snprintf(B, sizeof B, "%s", R(g, mx_bits(i, 39, 8), t, sizeof t));
            cbuf_expr(g, mx_bits(i, 34, 5), mx_bits(i, 20, 14) * 4, C, sizeof C);
        } else {
            operand_b(g, i, op, 'f', B, sizeof B);
            snprintf(C, sizeof C, "%s", R(g, mx_bits(i, 39, 8), t, sizeof t));
        }
        fexpr(fc, sizeof fc, C, false, false);
        fcmp(cmpx, sizeof cmpx, mx_bits(i, 48, 4), fc, "0.0");
        snprintf(e, sizeof e, "(%s ? %s : %s)", cmpx, A, B);
        store_u(g, rd, e);
        break;
    }
    case MX_SEL_r: case MX_SEL_c: case MX_SEL_i: {
        char pc[16];
        operand_b(g, i, op, 'i', B, sizeof B);
        pred_expr(g, mx_bits(i, 39, 3), mx_bit(i, 42), pc, sizeof pc);
        snprintf(e, sizeof e, "(%s ? %s : %s)", pc, A, B);
        store_u(g, rd, e);
        break;
    }
    case MX_LOP_r: case MX_LOP_c: case MX_LOP_i: {
        static const char *const ops[3] = {"&", "|", "^"};
        uint32_t lop = mx_bits(i, 41, 2);
        if (op == MX_LOP_c && mx_bits(i, 34, 5) == 2) {   /* handle | sampler handle */
            uint32_t off = mx_bits(i, 20, 14) * 4;
            if (rd != 255) {
                g->handle_tex[rd] = ra != 255 ? g->handle_tex[ra] : -1;
                g->handle_smp[rd] = off >= SMP_HANDLE_BASE ? (int)off : -1;
            }
            tracked = true;
            break;
        }
        operand_b(g, i, op, 'i', B, sizeof B);
        snprintf(fa, sizeof fa, mx_bit(i, 39) ? "(~%s)" : "%s", A);
        snprintf(fb, sizeof fb, mx_bit(i, 40) ? "(~%s)" : "%s", B);
        if (lop == 3) snprintf(e, sizeof e, "%s", fb);
        else snprintf(e, sizeof e, "(%s %s %s)", fa, ops[lop], fb);
        store_u(g, rd, e);
        break;
    }
    case MX_LOP32I: {
        static const char *const ops[4] = {"&", "|", "^", "&"};
        uint32_t lop = mx_bits(i, 53, 2);
        snprintf(B, sizeof B, "0x%08Xu", mx_bits(i, 20, 32));
        snprintf(fa, sizeof fa, mx_bit(i, 55) ? "(~%s)" : "%s", A);
        snprintf(fb, sizeof fb, mx_bit(i, 56) ? "(~%s)" : "%s", B);
        if (lop == 3) snprintf(e, sizeof e, "%s", fb);
        else snprintf(e, sizeof e, "(%s %s %s)", fa, ops[lop], fb);
        store_u(g, rd, e);
        break;
    }
    case MX_LOP3_r: case MX_LOP3_c: case MX_LOP3_i: {
        uint32_t lut = op == MX_LOP3_r ? mx_bits(i, 28, 8) : mx_bits(i, 48, 8);
        char terms[1200] = "0u";
        operand_b(g, i, op, 'i', B, sizeof B);
        snprintf(C, sizeof C, "%s", R(g, mx_bits(i, 39, 8), t, sizeof t));
        for (uint32_t m = 0; m < 8; m++) {
            if (!(lut >> m & 1)) continue;
            {
                char term[300];
                snprintf(term, sizeof term, " | (%s%s & %s%s & %s%s)", m & 4 ? "" : "~", A, m & 2 ? "" : "~", B, m & 1 ? "" : "~", C);
                strncat(terms, term, sizeof terms - strlen(terms) - 1);
            }
        }
        store_u(g, rd, terms);
        break;
    }
    case MX_IADD_r: case MX_IADD_c: case MX_IADD_i:
        operand_b(g, i, op, 'i', B, sizeof B);
        snprintf(e, sizeof e, "(%s%s + %s%s)", mx_bit(i, 49) ? "-" : "", A, mx_bit(i, 48) ? "-" : "", B);
        store_u(g, rd, e);
        break;
    case MX_IADD32I:
        snprintf(e, sizeof e, "(%s + 0x%08Xu)", A, mx_bits(i, 20, 32));
        store_u(g, rd, e);
        break;
    case MX_IADD3_r: case MX_IADD3_c: case MX_IADD3_i:
        operand_b(g, i, op, 'i', B, sizeof B);
        snprintf(e, sizeof e, "(%s + %s + %s)", A, B, R(g, mx_bits(i, 39, 8), t, sizeof t));
        store_u(g, rd, e);
        break;
    case MX_ISCADD_r: case MX_ISCADD_c: case MX_ISCADD_i:
        operand_b(g, i, op, 'i', B, sizeof B);
        snprintf(e, sizeof e, "((%s << %uu) + %s)", A, mx_bits(i, 39, 5), B);
        store_u(g, rd, e);
        break;
    case MX_SHL_r: case MX_SHL_c: case MX_SHL_i:
        operand_b(g, i, op, 'i', B, sizeof B);
        snprintf(e, sizeof e, "(%s << (%s & 31u))", A, B);
        store_u(g, rd, e);
        break;
    case MX_SHR_r: case MX_SHR_c: case MX_SHR_i:
        operand_b(g, i, op, 'i', B, sizeof B);
        if (mx_bit(i, 48)) snprintf(e, sizeof e, "uint(int(%s) >> int(%s & 31u))", A, B);
        else snprintf(e, sizeof e, "(%s >> (%s & 31u))", A, B);
        store_u(g, rd, e);
        break;
    case MX_IMNMX_r: case MX_IMNMX_c: case MX_IMNMX_i: {
        char pc[16];
        bool sgn = mx_bit(i, 48);
        operand_b(g, i, op, 'i', B, sizeof B);
        pred_expr(g, mx_bits(i, 39, 3), mx_bit(i, 42), pc, sizeof pc);
        if (sgn) snprintf(e, sizeof e, "uint(%s ? min(int(%s), int(%s)) : max(int(%s), int(%s)))", pc, A, B, A, B);
        else snprintf(e, sizeof e, "(%s ? min(%s, %s) : max(%s, %s))", pc, A, B, A, B);
        store_u(g, rd, e);
        break;
    }
    case MX_BFE_r: case MX_BFE_c: case MX_BFE_i:
        operand_b(g, i, op, 'i', B, sizeof B);
        snprintf(e, sizeof e, "uint(bitfieldExtract(%s(%s), int(%s & 0xFFu), int((%s >> 8) & 0xFFu)))", mx_bit(i, 48) ? "int" : "uint", A, B, B);
        store_u(g, rd, e);
        break;
    case MX_I2F_r: case MX_I2F_c: case MX_I2F_i: {
        operand_b(g, i, op, 'i', B, sizeof B);
        snprintf(fb, sizeof fb, mx_bit(i, 13) ? "float(int(%s))" : "float(%s)", B);
        if (mx_bit(i, 49)) { snprintf(fa, sizeof fa, "abs(%s)", fb); snprintf(fb, sizeof fb, "%s", fa); }
        if (mx_bit(i, 45)) { snprintf(fa, sizeof fa, "(-%s)", fb); snprintf(fb, sizeof fb, "%s", fa); }
        store_f(g, rd, fb, false);
        break;
    }
    case MX_F2I_r: case MX_F2I_c: case MX_F2I_i: {
        static const char *const rnd[4] = {"roundEven", "floor", "ceil", "trunc"};
        operand_b(g, i, op, 'f', B, sizeof B);
        fexpr(fb, sizeof fb, B, mx_bit(i, 49), mx_bit(i, 45));
        if (mx_bit(i, 12)) snprintf(e, sizeof e, "uint(int(%s(%s)))", rnd[mx_bits(i, 39, 2)], fb);
        else snprintf(e, sizeof e, "uint(max(%s(%s), 0.0))", rnd[mx_bits(i, 39, 2)], fb);
        store_u(g, rd, e);
        break;
    }
    case MX_F2F_r: case MX_F2F_c: case MX_F2F_i: {
        static const char *const rnd[8] = {"", "roundEven", "floor", "ceil", "trunc", "", "", ""};
        operand_b(g, i, op, 'f', B, sizeof B);
        fexpr(fb, sizeof fb, B, mx_bit(i, 49), mx_bit(i, 45));
        if (mx_bit(i, 42) && rnd[mx_bits(i, 39, 2) + 1][0]) snprintf(e, sizeof e, "%s(%s)", rnd[mx_bits(i, 39, 2) + 1], fb);
        else snprintf(e, sizeof e, "%s", fb);
        store_f(g, rd, e, mx_bit(i, 50));
        break;
    }
    case MX_IPA: {
        uint32_t addr = mx_bits(i, 28, 10), mode = mx_bits(i, 54, 2);
        char v[200];
        attr_read(g, addr, v, sizeof v);
        if (mode == 1) {   /* multiply by the multiplier register */
            snprintf(e, sizeof e, "uintBitsToFloat(%s) * uintBitsToFloat(%s)", v, R(g, mx_bits(i, 20, 8), t, sizeof t));
            store_f(g, rd, e, mx_bit(i, 51));
        } else if (mx_bit(i, 51)) {
            snprintf(e, sizeof e, "uintBitsToFloat(%s)", v);
            store_f(g, rd, e, true);
        } else {
            store_u(g, rd, v);
        }
        break;
    }
    case MX_ALD: {
        uint32_t addr = mx_bits(i, 20, 10), n = mx_bits(i, 47, 2) + 1;
        if (ra != 255 || mx_bit(i, 32)) { snprintf(g->err, sizeof g->err, "indexed or output ALD"); break; }
        for (uint32_t k = 0; k < n; k++) {
            char v[200];
            attr_read(g, addr + 4 * k, v, sizeof v);
            store_u(g, rd == 255 ? 255 : rd + k, v);
        }
        break;
    }
    case MX_AST: {
        uint32_t addr = mx_bits(i, 20, 10), n = mx_bits(i, 47, 2) + 1;
        if (ra != 255) { snprintf(g->err, sizeof g->err, "indexed AST"); break; }
        for (uint32_t k = 0; k < n; k++) attr_write(g, addr + 4 * k, R(g, rd + k, t, sizeof t));
        break;
    }
    case MX_LDC: {
        uint32_t slot = mx_bits(i, 36, 5);
        int off = (int)(mx_bits(i, 20, 16) << 16) >> 16;
        if (slot >= 3) {
            g->cbufs |= 1u << slot;
            snprintf(e, sizeof e, "cb%u.d[(%s + %du) / 16u][((%s + %du) / 4u) %% 4u]", slot, A, off, A, off);
            store_u(g, rd, e);
        } else {
            snprintf(g->err, sizeof g->err, "LDC from c[%u]", slot);
        }
        break;
    }
    case MX_S2R: {
        uint32_t sr = mx_bits(i, 20, 8);
        if (sr == 0x12) store_u(g, rd, "0x3F800000u");   /* Y direction: +1 */
        else { snprintf(e, sizeof e, "0u /* SR 0x%X */", sr); store_u(g, rd, e); }
        break;
    }
    case MX_TEX: case MX_TEX_B: case MX_TLD: case MX_TLD_B: case MX_TLD4: case MX_TLD4_B: case MX_TXQ: case MX_TXQ_B:
    case MX_TMML: case MX_TMML_B: case MX_TXD: case MX_TXD_B: case MX_TEXS: case MX_TLDS: case MX_TLD4S:
        emit_tex(g, i, op);
        break;
    default:
        snprintf(g->err, sizeof g->err, "%s (%016llX) isn't translated yet", mx_name(op), (unsigned long long)i);
        break;
    }
    if (!tracked && rd != 255 && op != MX_AST && op != MX_FSETP_r && op != MX_FSETP_c && op != MX_FSETP_i && op != MX_ISETP_r &&
        op != MX_ISETP_c && op != MX_ISETP_i && op != MX_PSETP && op != MX_BRA && op != MX_SSY && op != MX_SYNC && op != MX_EXIT &&
        op != MX_NOP && op != MX_KIL && op != MX_DEPBAR) {
        g->handle_tex[rd] = -1;   /* the register now holds something else */
        g->handle_smp[rd] = -1;
    }
    if (guarded) sbf(&g->body, "  }\n");
}

/* ---- control flow ---- */

static int64_t target_of(const mx_program *p, size_t idx)
{
    int64_t t = ((int64_t)idx * 8 + 8 + ((int32_t)(mx_bits(p->insn[idx], 20, 24) << 8) >> 8)) / 8;
    if (t >= 0 && mx_is_sched((size_t)t)) t++;
    return t;
}

static void emit_control(gen *g, size_t idx)
{
    uint64_t i = g->p->insn[idx];
    mx_op op = mx_decode(i);
    bool guarded = mx_bits(i, 16, 4) != 7;
    char pe[16] = "true";
    if (guarded) pred_expr(g, mx_bits(i, 16, 3), mx_bit(i, 19), pe, sizeof pe);
    switch (op) {
    case MX_EXIT:
        sbf(&g->body, "  if (%s) {\n", pe);
        emit_outputs(g);
        sbf(&g->body, "    return;\n  }\n");
        break;
    case MX_KIL:
        sbf(&g->body, "  if (%s) discard;\n", pe);
        break;
    case MX_BRA:
        if (g->branches) sbf(&g->body, "  if (%s) { pc = %lldu; break; }\n", pe, (long long)target_of(g->p, idx));
        break;
    case MX_SSY:
        sbf(&g->body, "  ssy[ssy_sp++] = %lldu;\n", (long long)target_of(g->p, idx));
        break;
    case MX_SYNC:
        sbf(&g->body, "  if (%s) { pc = ssy[--ssy_sp]; break; }\n", pe);
        break;
    case MX_PBK:
        sbf(&g->body, "  pbk[pbk_sp++] = %lldu;\n", (long long)target_of(g->p, idx));
        break;
    case MX_BRK:
        sbf(&g->body, "  if (%s) { pc = pbk[--pbk_sp]; break; }\n", pe);
        break;
    default:
        snprintf(g->err, sizeof g->err, "%s isn't translated yet", mx_name(op));
        break;
    }
}

static bool is_control(mx_op op)
{
    return op == MX_EXIT || op == MX_KIL || op == MX_BRA || op == MX_SSY || op == MX_SYNC || op == MX_PBK || op == MX_BRK ||
           op == MX_CAL || op == MX_RET || op == MX_PCNT || op == MX_CONT || op == MX_BRX;
}

/* ---- the program ---- */

bool mx_read_control(const uint8_t *control, size_t len, mx_control *out)
{
    if (len < 0x710 || control[0] != 0x34 || control[1] != 0x12 || control[2] != 0x76 || control[3] != 0x98) return false;
    memcpy(&out->code_size, control + 0x6F8, 4);
    memcpy(&out->pool_size, control + 0x6FC, 4);
    memcpy(&out->pool_offset, control + 0x700, 4);
    memcpy(&out->code_offset, control + 0x708, 4);
    return true;
}

char *mx_to_glsl(const mx_program *p, const mx_extra *x, char *err, size_t cap)
{
    gen g;
    sb out = {0};
    size_t last = p->count;
    memset(&g, 0, sizeof g);
    g.p = p;
    g.x = x;
    for (int k = 0; k < 256; k++) g.handle_tex[k] = g.handle_smp[k] = -1;
    if (!(g.target = calloc(p->count + 1, 1))) return NULL;
    /* pixel inputs that are flat (SPH: 2 bits per component, 1 = constant) */
    if (p->stage == 1)
        for (int a = 0; a < 32; a++) {
            uint32_t bits = (p->sph[6 + a / 4] >> ((a % 4) * 8)) & 0xFF;
            g.flat_in[a] = bits && (bits & 0x55) == (bits & 0xFF) && (bits & 0xAA) == 0;
        }
    /* the terminating self-branch isn't part of the program */
    for (size_t k = 0; k < p->count; k++)
        if (!mx_is_sched(k) && mx_decode(p->insn[k]) == MX_BRA && target_of(p, k) <= (int64_t)k && target_of(p, k) >= (int64_t)k - 1) {
            last = k;
            break;
        }
    for (size_t k = 0; k < last; k++) {
        mx_op op;
        if (mx_is_sched(k)) continue;
        op = mx_decode(p->insn[k]);
        if (op == MX_BRA || op == MX_SSY || op == MX_PBK) {
            int64_t t = target_of(p, k);
            if (t >= 0 && (size_t)t <= last) g.target[t] = true;
            if (op == MX_BRA) g.branches = true;
        }
        if (op == MX_SYNC || op == MX_BRK) g.branches = true;
    }
    for (size_t k = 0; k < last && !g.err[0]; k++) {
        mx_op op;
        if (mx_is_sched(k)) continue;
        if (g.branches && g.target[k]) sbf(&g.body, "  case %zuu:\n", k);
        op = mx_decode(p->insn[k]);
        if (is_control(op)) emit_control(&g, k);
        else emit(&g, k);
    }
    if (g.err[0]) {
        snprintf(err, cap, "%s", g.err);
        free(g.body.p);
        free(g.target);
        return NULL;
    }
    /* header */
    sbf(&out, "#version 450\n// translated from Maxwell code by Penguin Explosion\n");
    if (p->stage == 0) sbf(&out, "out gl_PerVertex { vec4 gl_Position; float gl_PointSize; };\n");
    for (uint32_t s = 3; s < 32; s++)
        if (g.cbufs >> s & 1)
            sbf(&out, "layout(std140, binding = %u) uniform cbuf%u_block { uvec4 d[4096]; } cb%u;\n", p->stage * BINDINGS_PER_STAGE + (s - 3), s, s);
    for (int t = 0; t < MAX_TEX; t++) {
        static const char *const kinds[5] = {"", "1D", "2D", "3D", "Cube"};
        int code = g.tex_dim[t];
        if (!code) continue;
        sbf(&out, "layout(binding = %d) uniform sampler%s%s%s tex%d;\n", p->stage * BINDINGS_PER_STAGE + t, kinds[code & 7],
            code & 8 ? "Array" : "", code & 16 ? "Shadow" : "", t);
    }
    for (int a = 0; a < 32; a++)
        if (g.in_used[a])
            sbf(&out, "layout(location = %d) %sin vec4 in_attr%d;\n", a, p->stage == 1 && g.flat_in[a] ? "flat " : "", a);
    for (int a = 0; a < 32; a++)
        if (g.out_used[a]) sbf(&out, "layout(location = %d) out vec4 out_attr%d;\n", a, a);
    if (p->stage == 1)
        for (uint32_t t = 0; t < 8; t++)
            if ((p->sph[18] >> (t * 4)) & 15) sbf(&out, "layout(location = %u) out vec4 o_color%u;\n", t, t);
    sbf(&out, "void main()\n{\n");
    for (int r = 0; r < 255; r++)
        if (g.reg[r]) sbf(&out, "    uint r%d = 0u;\n", r);
    for (int q = 0; q < 7; q++)
        if (g.pred[q]) sbf(&out, "    bool p%d = false;\n", q);
    if (g.branches) {
        sbf(&out, "    uint ssy[16], pbk[16];\n    int ssy_sp = 0, pbk_sp = 0;\n    uint pc = 0u;\n    for (;;) {\n  switch (pc) {\n  case 0u:\n");
        sbf(&out, "%s", g.body.p ? g.body.p : "");
        sbf(&out, "  default:\n    return;\n  }\n    }\n");
    } else {
        sbf(&out, "%s", g.body.p ? g.body.p : "");
    }
    sbf(&out, "}\n");
    free(g.body.p);
    free(g.target);
    return out.p;
}
