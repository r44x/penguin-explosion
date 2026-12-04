#include "recomp/codegen.h"

#include "core/fs.h"
#include "core/log.h"
#include "hos/memory.h"

#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* NEON: which encodings the interpreter takes (the element operations themselves run in the
   generated code) */
#define NEON_FMAF(x, y, z) fmaf(x, y, z)
#define NEON_MINMAXF(x, y, min) ((min) ? fminf(x, y) : fmaxf(x, y))
#define NEON_SQRTF(x) sqrtf(x)
#include "cpu/neon_ops.h"
#include "cpu/a32_ops.h"

/* ---- decoding what the analysis needs ---- */

#define COND(i) ((i) >> 28)
#define CLASS(i) (((i) >> 25) & 7)

static uint32_t branch_target(uint32_t a, uint32_t i) { return a + 8 + (uint32_t)(((int32_t)(i << 8)) >> 6); }
static bool is_b(uint32_t i) { return CLASS(i) == 5 && COND(i) != 0xF; }                 /* B / BL */
static bool is_bx(uint32_t i) { return (i & 0x0FFFFFF0) == 0x012FFF10; }
static bool is_blx_reg(uint32_t i) { return (i & 0x0FFFFFF0) == 0x012FFF30; }
static bool is_svc(uint32_t i) { return COND(i) != 0xF && ((i >> 24) & 0xF) == 0xF; }

/* Data processing (the interpreter's classes 0 and 1 less multiplies, misc and MOVW/MOVT). */
static bool is_dp(uint32_t i)
{
    if (COND(i) == 0xF) return false;
    if (CLASS(i) == 0) return (i & 0x90) != 0x90 && (i & 0x01900000) != 0x01000000;
    if (CLASS(i) == 1) return (i & 0x01900000) != 0x01000000;
    return false;
}

/* Does the instruction write the PC (a branch the analysis can't follow)? */
static bool writes_pc(uint32_t i)
{
    if (COND(i) == 0xF) return false;
    if (is_bx(i) || is_blx_reg(i)) return true;
    if (CLASS(i) == 4) return (i >> 20 & 1) && (i >> 15 & 1);                              /* LDM with pc */
    if (CLASS(i) == 2 || (CLASS(i) == 3 && !(i & 0x10))) return (i >> 20 & 1) && ((i >> 12) & 15) == 15;   /* LDR pc */
    if (is_dp(i)) {
        uint32_t op = (i >> 21) & 15;
        return ((i >> 12) & 15) == 15 && !(op >= 8 && op <= 11);
    }
    return false;
}

/* ---- the analysis: functions and their blocks ---- */

typedef struct {
    uint32_t entry;
    uint32_t *insns;        /* indices into the text, sorted */
    uint32_t n;
} func;

typedef struct {
    const cg_module *m;
    uint32_t base, count;   /* text start, instructions */
    uint8_t *flags;         /* per instruction */
    uint32_t *stamp;        /* per instruction: the function being explored that holds it */
    func *funcs;
    uint32_t nfuncs, capfuncs;
    uint32_t *work;         /* function entries still to explore */
    uint32_t nwork, capwork;
} analysis;

enum { F_ENTRY = 1, F_LABEL = 2, F_QUEUED = 4 };

static bool in_text(const analysis *an, uint32_t a) { return a >= an->base && a - an->base < an->count * 4 && !(a & 3); }
static uint32_t idx(const analysis *an, uint32_t a) { return (a - an->base) / 4; }
static uint32_t ins_at(const analysis *an, uint32_t a) { (void)an; return mem_rd32(a); }

static void queue_entry(analysis *an, uint32_t a)
{
    if (!in_text(an, a)) return;
    an->flags[idx(an, a)] |= F_ENTRY | F_LABEL;
    if (an->flags[idx(an, a)] & F_QUEUED) return;
    an->flags[idx(an, a)] |= F_QUEUED;
    if (an->nwork == an->capwork) {
        uint32_t cap = an->capwork ? an->capwork * 2 : 4096, *w = realloc(an->work, cap * sizeof *w);
        if (!w) return;
        an->work = w;
        an->capwork = cap;
    }
    an->work[an->nwork++] = a;
}

static int cmp_u32(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

#define MAX_FUNC_INSNS 60000

/* Follows the code from one entry: sequential flow and branches inside the module; calls queue
   new functions. Branches to another function's entry are tail calls (they leave). */
static bool explore(analysis *an, uint32_t entry)
{
    uint32_t *stack = NULL, nstack = 0, capstack = 0, stamp = an->nfuncs + 1;
    func fn = {entry, NULL, 0};
    uint32_t capi = 0;
    bool ok = true;
#define PUSH(x) do { if (nstack == capstack) { uint32_t c_ = capstack ? capstack * 2 : 256, *s_ = realloc(stack, c_ * 4); \
        if (!s_) { ok = false; break; } stack = s_; capstack = c_; } stack[nstack++] = (x); } while (0)
    PUSH(entry);
    while (ok && nstack) {
        uint32_t a = stack[--nstack], i;
        if (!in_text(an, a) || an->stamp[idx(an, a)] == stamp || fn.n >= MAX_FUNC_INSNS) continue;
        /* running into another function (after a call that doesn't return, say): that one is
           its own C function, reached through the dispatcher */
        if (a != entry && (an->flags[idx(an, a)] & F_ENTRY)) continue;
        an->stamp[idx(an, a)] = stamp;
        if (fn.n == capi) {
            uint32_t c2 = capi ? capi * 2 : 64, *p = realloc(fn.insns, c2 * 4);
            if (!p) { ok = false; break; }
            fn.insns = p;
            capi = c2;
        }
        fn.insns[fn.n++] = idx(an, a);
        i = ins_at(an, a);
        if (is_b(i)) {
            uint32_t t = branch_target(a, i);
            if (i & (1u << 24)) {                       /* BL: a call, then the return site */
                queue_entry(an, t);
                if (in_text(an, a + 4)) an->flags[idx(an, a + 4)] |= F_LABEL;
                PUSH(a + 4);
                continue;
            }
            if (in_text(an, t)) {
                if (!(an->flags[idx(an, t)] & F_ENTRY) || t == entry) {
                    an->flags[idx(an, t)] |= F_LABEL;
                    PUSH(t);
                }
            }
            if (COND(i) != 0xE) PUSH(a + 4);
            continue;
        }
        if (COND(i) == 0xF && CLASS(i) == 5) {          /* BLX to Thumb: interpreted; carry on after */
            if (in_text(an, a + 4)) an->flags[idx(an, a + 4)] |= F_LABEL;
            PUSH(a + 4);
            continue;
        }
        if (is_svc(i) || is_blx_reg(i)) {                /* the code resumes after these */
            if (in_text(an, a + 4)) an->flags[idx(an, a + 4)] |= F_LABEL;
            PUSH(a + 4);
            continue;
        }
        if (is_dp(i) && !(i & (1u << 25)) && !(i & 0x10) && ((i >> 21) & 15) == 4 && ((i >> 16) & 15) == 15 &&
            ((i >> 12) & 15) == 15 && ((i >> 5) & 3) == 0 && ((i >> 7) & 31) == 2) {
            /* a switch: ADD pc, pc, Rm, LSL #2 jumps into the table of B instructions that follows
               (pc reads as this + 8); each case is code to explore and an address to resume at */
            for (uint32_t k = 0; k < 4096; k++) {
                uint32_t t = a + 8 + 4 * k, w;
                if (!in_text(an, t)) break;
                w = ins_at(an, t);
                if (!is_b(w) || COND(w) != 0xE || (w & (1u << 24))) break;
                if (an->flags[idx(an, t)] & F_ENTRY) break;
                an->flags[idx(an, t)] |= F_LABEL;
                PUSH(t);
            }
        }
        if (is_dp(i) && !(i & (1u << 25)) && (i & 0xFF0) == 0 && ((i >> 21) & 15) == 4 && ((i >> 12) & 15) == 15 &&
            ((i >> 16) & 15) != 15) {
            /* the other switch form (glslc is full of them): ADR Rn, table; LDR Rm, [Rn, Ri, LSL #2];
               ADD pc, Rn, Rm, with the table holding offsets from its own start, its size bounded by a
               CMP Ri, #n a few instructions before */
            uint32_t rn = (i >> 16) & 15, table = 0, count = 0, near = 0, ri = 16;
            /* the bound check can sit a dozen instructions up (the compiler fills the gap with
               unrelated loads, main 0x398F28), so look for CMP on the LDR's index register that far,
               and only take another register's CMP when it is close */
            for (uint32_t k = 1; k <= 24 && a >= an->base + 4 * k; k++) {
                uint32_t w = ins_at(an, a - 4 * k);
                if (!table && is_dp(w) && (w & (1u << 25)) && ((w >> 21) & 15) == 4 && ((w >> 16) & 15) == 15 &&
                    ((w >> 12) & 15) == rn) {
                    uint32_t rot = (w >> 7) & 0x1E, v = w & 0xFF;
                    table = a - 4 * k + 8 + (rot ? (v >> rot) | (v << (32 - rot)) : v);
                }
                if (ri == 16 && (w & 0x0FFF0FF0) == (0x07900100 | (rn << 16)))   /* LDR Rm, [Rn, Ri, LSL #2] */
                    ri = w & 15;
                if (is_dp(w) && (w & (1u << 25)) && ((w >> 20) & 0x1F) == 0x15) {   /* CMP Rx, #imm */
                    uint32_t rot = (w >> 7) & 0x1E, v = w & 0xFF, n = (rot ? (v >> rot) | (v << (32 - rot)) : v) + 1;
                    if (!near && k <= 8) near = n;
                    if (!count && ((w >> 16) & 15) == ri) count = n;
                }
            }
            if (!count) count = near;
            if (table && count && count <= 4096 && in_text(an, table))
                for (uint32_t k = 0; k < count && in_text(an, table + 4 * k); k++) {
                    uint32_t t = table + ins_at(an, table + 4 * k);
                    if (!in_text(an, t) || (an->flags[idx(an, t)] & F_ENTRY)) continue;
                    an->flags[idx(an, t)] |= F_LABEL;
                    PUSH(t);
                }
        }
        if (is_dp(i) && !(i & (1u << 25)) && (i & 0xFF0) == 0 && ((i >> 21) & 15) == 4 && ((i >> 16) & 15) == 15 &&
            ((i >> 12) & 15) != 15) {
            /* position-independent code taking a function's address (a callback, a vtable built in
               code): LDR Rm, [pc, #x] loads an offset from a literal pool, ADD Rd, pc, Rm makes it an
               address. A target in the code that starts like a function becomes an entry. */
            uint32_t rm = i & 15;
            for (uint32_t k = 1; k <= 8 && a >= an->base + 4 * k; k++) {
                uint32_t w = ins_at(an, a - 4 * k);
                if ((w & 0x0F7F0000) == 0x051F0000 && ((w >> 12) & 15) == rm) {   /* LDR Rm, [pc, #+-imm12] */
                    uint32_t lit = a - 4 * k + 8 + ((w >> 23) & 1 ? (w & 0xFFF) : (uint32_t)-(int32_t)(w & 0xFFF)), t;
                    if (!in_text(an, lit) && !mem_ok(lit, 4, MEM_R)) break;
                    t = a + 8 + mem_rd32(lit);
                    if (in_text(an, t) && (ins_at(an, t) & 0xFFFF0000) == 0xE92D0000)   /* starts with PUSH */
                        queue_entry(an, t);
                    break;
                }
                if (((w >> 12) & 15) == rm && is_dp(w)) break;   /* Rm set by something else */
            }
        }
        if ((i & 0xFFFFFFF0) == 0xE12FFF10) {
            /* a computed jump into an unrolled run (the SDK's division, sdk 0x91B2B94): ADD Rx, pc,
               #end; SUB Rx, Rx, Rk, LSL #n...; BX Rx lands somewhere between here and end, so
               every instruction up to end is a place to resume at */
            uint32_t rx = i & 15, end = 0;
            bool scaled = false;
            for (uint32_t k = 1; k <= 8 && a >= an->base + 4 * k; k++) {
                uint32_t w = ins_at(an, a - 4 * k);
                if (!is_dp(w) || ((w >> 12) & 15) != rx) continue;
                if (!(w & (1u << 25)) && ((w >> 16) & 15) == rx && (((w >> 21) & 15) == 2 || ((w >> 21) & 15) == 4)) {
                    scaled = true;                      /* SUB/ADD Rx, Rx, register */
                    continue;
                }
                if ((w & (1u << 25)) && ((w >> 21) & 15) == 4 && ((w >> 16) & 15) == 15) {
                    uint32_t rot = (w >> 7) & 0x1E, v = w & 0xFF;
                    end = a - 4 * k + 8 + (rot ? (v >> rot) | (v << (32 - rot)) : v);
                }
                break;
            }
            if (scaled && end > a && end - a <= 16384)
                for (uint32_t t = a + 4; t <= end && in_text(an, t); t += 4) {
                    if (an->flags[idx(an, t)] & F_ENTRY) break;
                    an->flags[idx(an, t)] |= F_LABEL;
                    PUSH(t);
                }
            continue;
        }
        if (writes_pc(i) && COND(i) == 0xE) continue;   /* an exit the analysis can't follow */
        PUSH(a + 4);
    }
#undef PUSH
    free(stack);
    if (!ok || !fn.n) {
        free(fn.insns);
        return ok;
    }
    qsort(fn.insns, fn.n, sizeof *fn.insns, cmp_u32);
    if (an->nfuncs == an->capfuncs) {
        uint32_t c2 = an->capfuncs ? an->capfuncs * 2 : 1024;
        func *f = realloc(an->funcs, c2 * sizeof *f);
        if (!f) { free(fn.insns); return false; }
        an->funcs = f;
        an->capfuncs = c2;
    }
    an->funcs[an->nfuncs++] = fn;
    return true;
}

/* ---- emitting C ---- */

typedef struct {
    char *buf;              /* the current function's C */
    size_t len, cap;
    const analysis *an;
    const func *fn;
    uint32_t *member;       /* per instruction: function index + 1 when it's in the current function */
    uint32_t me;
    cg_stats *st;
    uint32_t pending;       /* instructions emitted since c->steps was last brought up to date */
    uint32_t ca, ci;        /* the instruction being emitted: its address and word */
} emitter;

static void out(emitter *e, const char *fmt, ...);

/* c->steps is kept in batches: brought up to date before anything that can leave a straight run
   of code (labels, branches, calls, pc writes, the interpreter), so it stays exact. */
static void flush_steps(emitter *e, int n, const char *ind)
{
    if (n > 0) out(e, "%sc->steps += %d;\n", ind, n);
    else if (n < 0) out(e, "%sc->steps -= %d;\n", ind, -n);
}

static void out(emitter *e, const char *fmt, ...)
{
    va_list ap;
    int n;
    for (;;) {
        size_t room = e->cap - e->len;
        va_start(ap, fmt);
        n = vsnprintf(e->buf ? e->buf + e->len : NULL, e->buf ? room : 0, fmt, ap);
        va_end(ap);
        if (n < 0) return;
        if (e->buf && (size_t)n < room) { e->len += (size_t)n; return; }
        {
            size_t cap = (e->cap + (size_t)n + 1) * 2;
            char *b = realloc(e->buf, cap);
            if (!b) return;
            e->buf = b;
            e->cap = cap;
        }
    }
}

static bool in_fn(const emitter *e, uint32_t a) { return in_text(e->an, a) && e->member[idx(e->an, a)] == e->me; }

static const char *const cond_c[15] = {
    "c->z", "!c->z", "c->c", "!c->c", "c->n", "!c->n", "c->v", "!c->v",
    "(c->c && !c->z)", "(!c->c || c->z)", "(c->n == c->v)", "(c->n != c->v)",
    "(!c->z && c->n == c->v)", "(c->z || c->n != c->v)", "1"};

/* A register as a C expression: the PC reads as the instruction address + 8. */
static void reg(char *out, size_t cap, uint32_t r, uint32_t a)
{
    if (r == 15) snprintf(out, cap, "0x%08Xu", a + 8);
    else snprintf(out, cap, "c->r[%u]", r);
}

/* A jump to t: a goto inside the function (checking the budget when it goes backwards), else back
   to the dispatcher. */
static void jump(emitter *e, uint32_t a, uint32_t t, const char *ind)
{
    if (in_fn(e, t)) {
        if (t <= a)
            out(e, "%sif (c->steps >= c->steps_end || c->halt) { c->pc = 0x%08Xu; c->at_check = 1; return A32_OK; }\n", ind, t);
        out(e, "%sgoto L_%08X;\n", ind, t);
    } else if (t <= a) {   /* backward out of the function: a check point too (a32_exact_slices) */
        out(e, "%sc->pc = 0x%08Xu; c->at_check = 1; return A32_OK;\n", ind, t);
    } else {
        out(e, "%sc->pc = 0x%08Xu; return A32_OK;\n", ind, t);
    }
}

/* Operand 2 of a data-processing instruction (not shifted by a register): its value in b_ and,
   when carry is set, the shifter's carry-out in sc_. */
static void operand2(emitter *e, uint32_t a, uint32_t i, bool imm, bool carry)
{
    char rm[32];
    if (imm) {
        uint32_t rot = (i >> 7) & 0x1E, v = i & 0xFF;
        uint32_t b = rot ? (v >> rot) | (v << (32 - rot)) : v;
        out(e, "        b_ = 0x%08Xu;\n", b);
        if (carry) {
            if (rot) out(e, "        sc_ = %u;\n", b >> 31);
            else out(e, "        sc_ = c->c;\n");
        }
        return;
    }
    {
        uint32_t t = (i >> 5) & 3, n = (i >> 7) & 31;
        reg(rm, sizeof rm, i & 15, a);
        out(e, "        m_ = %s;\n", rm);
        switch (t) {
        case 0:
            if (n == 0) {
                out(e, "        b_ = m_;\n");
                if (carry) out(e, "        sc_ = c->c;\n");
            } else {
                out(e, "        b_ = m_ << %u;\n", n);
                if (carry) out(e, "        sc_ = (uint8_t)((m_ >> %u) & 1);\n", 32 - n);
            }
            break;
        case 1:
            if (n == 0) {
                out(e, "        b_ = 0;\n");
                if (carry) out(e, "        sc_ = (uint8_t)(m_ >> 31);\n");
            } else {
                out(e, "        b_ = m_ >> %u;\n", n);
                if (carry) out(e, "        sc_ = (uint8_t)((m_ >> %u) & 1);\n", n - 1);
            }
            break;
        case 2:
            if (n == 0) {
                out(e, "        b_ = (uint32_t)((int32_t)m_ >> 31);\n");
                if (carry) out(e, "        sc_ = (uint8_t)(m_ >> 31);\n");
            } else {
                out(e, "        b_ = (uint32_t)((int32_t)m_ >> %u);\n", n);
                if (carry) out(e, "        sc_ = (uint8_t)((m_ >> %u) & 1);\n", n - 1);
            }
            break;
        default:
            if (n == 0) {   /* RRX */
                out(e, "        b_ = (m_ >> 1) | ((uint32_t)c->c << 31);\n");
                if (carry) out(e, "        sc_ = (uint8_t)(m_ & 1);\n");
            } else {
                out(e, "        b_ = (m_ >> %u) | (m_ << %u);\n", n, 32 - n);
                if (carry) out(e, "        sc_ = (uint8_t)(b_ >> 31);\n");
            }
            break;
        }
    }
}

/* Operand 2 (not shifted by a register, no carry-out needed) as one C expression: TinyCC puts every
   assignment through the stack, so a single statement is much shorter than the m_/b_/a_ chain. */
static void operand2_expr(char *b, size_t cap, uint32_t a, uint32_t i, bool imm)
{
    char rm[32];
    uint32_t t = (i >> 5) & 3, n = (i >> 7) & 31;
    if (imm) {
        uint32_t rot = (i >> 7) & 0x1E, v = i & 0xFF;
        snprintf(b, cap, "0x%08Xu", rot ? (v >> rot) | (v << (32 - rot)) : v);
        return;
    }
    reg(rm, sizeof rm, i & 15, a);
    switch (t) {
    case 0: if (n) snprintf(b, cap, "(%s << %u)", rm, n); else snprintf(b, cap, "%s", rm); break;
    case 1: if (n) snprintf(b, cap, "(%s >> %u)", rm, n); else snprintf(b, cap, "0u"); break;
    case 2: snprintf(b, cap, "(uint32_t)((int32_t)%s >> %u)", rm, n ? n : 31); break;
    default:
        if (n) snprintf(b, cap, "((%s >> %u) | (%s << %u))", rm, n, rm, 32 - n);
        else snprintf(b, cap, "((%s >> 1) | ((uint32_t)c->c << 31))", rm);
        break;
    }
}

/* Where the interpreter stops at an instruction (undefined, BKPT): as FB does, it doesn't count and
   the pc points at it. Emitted in place of the instruction (or after the part the interpreter did). */
static bool stop_at(emitter *e, const char *stop)
{
    flush_steps(e, (int)e->pending - 1, "        ");
    out(e, "        c->pc = 0x%08Xu; c->r[15] = 0x%08Xu; c->stop_insn = 0x%08Xu; return %s;\n", e->ca, e->ca, e->ci, stop);
    return true;
}

static bool undef(emitter *e) { return stop_at(e, "A32_UNDEF"); }

/* An instruction that moves the pc where the analysis doesn't expect it (BX with odd encodings,
   LDRD into lr and pc): everything so far counts (this one too), then back to the dispatcher. The
   count is only on this path: the other (a failed condition) still has it pending. */
static void leave_bx(emitter *e, const char *v)
{
    flush_steps(e, (int)e->pending, "        ");
    out(e, "        BXW(%s); return A32_OK;\n", v);
}

/* MSR to the APSR (the interpreter's msr_flags): mask 8 NZCVQ, 4 GE; v is a C expression */
static void emit_msr(emitter *e, uint32_t mask, const char *v)
{
    if (!(mask & 12)) return;
    out(e, "        v_ = %s;\n", v);
    if (mask & 8) out(e, "        c->n = (uint8_t)(v_ >> 31 & 1); c->z = (uint8_t)(v_ >> 30 & 1); c->c = (uint8_t)(v_ >> 29 & 1);"
                         " c->v = (uint8_t)(v_ >> 28 & 1); c->q = (uint8_t)(v_ >> 27 & 1);\n");
    if (mask & 4) out(e, "        c->ge = (uint8_t)(v_ >> 16 & 15);\n");
}

static bool emit_dp(emitter *e, uint32_t a, uint32_t i, bool imm)
{
    uint32_t op = (i >> 21) & 15, s = (i >> 20) & 1, rn = (i >> 16) & 15, rd = (i >> 12) & 15;
    bool logical = op <= 1 || op == 8 || op == 9 || op >= 12, write = !(op >= 8 && op <= 11);
    char ra[32];
    reg(ra, sizeof ra, rn, a);
    if (rd == 15 && write) {   /* a computed jump: the result goes to pc, interworking like BX */
        char b[96], expr[256];
        if (s) return undef(e);   /* exception return: the interpreter stops */
        if (!imm && (i & 0x10)) {   /* shifted by a register */
            char rm[32], rs[32];
            reg(rm, sizeof rm, i & 15, a);
            reg(rs, sizeof rs, (i >> 8) & 15, a);
            out(e, "        b_ = pen_shr(%s, %u, %s & 0xFFu, c->c, &sc_);\n", rm, (i >> 5) & 3, rs);
            snprintf(b, sizeof b, "b_");
        } else {
            operand2_expr(b, sizeof b, a, i, imm);
        }
        switch (op) {
        case 0: snprintf(expr, sizeof expr, "%s & %s", ra, b); break;
        case 1: snprintf(expr, sizeof expr, "%s ^ %s", ra, b); break;
        case 2: snprintf(expr, sizeof expr, "%s - %s", ra, b); break;
        case 3: snprintf(expr, sizeof expr, "%s - %s", b, ra); break;
        case 4: snprintf(expr, sizeof expr, "%s + %s", ra, b); break;
        case 5: snprintf(expr, sizeof expr, "%s + %s + c->c", ra, b); break;
        case 6: snprintf(expr, sizeof expr, "%s - %s - 1u + c->c", ra, b); break;
        case 7: snprintf(expr, sizeof expr, "%s - %s - 1u + c->c", b, ra); break;
        case 12: snprintf(expr, sizeof expr, "%s | %s", ra, b); break;
        case 13: snprintf(expr, sizeof expr, "%s", b); break;
        case 14: snprintf(expr, sizeof expr, "%s & ~%s", ra, b); break;
        default: snprintf(expr, sizeof expr, "~%s", b); break;
        }
        out(e, "        v_ = %s;\n        BXW(v_); return A32_OK;\n", expr);
        return true;
    }
    if (!s && write && (imm || !(i & 0x10))) {   /* no flags: one statement */
        char b[96];
        operand2_expr(b, sizeof b, a, i, imm);
        switch (op) {
        case 0: out(e, "        c->r[%u] = %s & %s;\n", rd, ra, b); break;
        case 1: out(e, "        c->r[%u] = %s ^ %s;\n", rd, ra, b); break;
        case 2: out(e, "        c->r[%u] = %s - %s;\n", rd, ra, b); break;
        case 3: out(e, "        c->r[%u] = %s - %s;\n", rd, b, ra); break;
        case 4: out(e, "        c->r[%u] = %s + %s;\n", rd, ra, b); break;
        case 5: out(e, "        c->r[%u] = %s + %s + c->c;\n", rd, ra, b); break;
        case 6: out(e, "        c->r[%u] = %s - %s - 1u + c->c;\n", rd, ra, b); break;
        case 7: out(e, "        c->r[%u] = %s - %s - 1u + c->c;\n", rd, b, ra); break;
        case 12: out(e, "        c->r[%u] = %s | %s;\n", rd, ra, b); break;
        case 13: out(e, "        c->r[%u] = %s;\n", rd, b); break;
        case 14: out(e, "        c->r[%u] = %s & ~%s;\n", rd, ra, b); break;
        default: out(e, "        c->r[%u] = ~%s;\n", rd, b); break;
        }
        return true;
    }
    if (s && !logical && (imm || !(i & 0x10))) {   /* arithmetic setting flags: no shifter carry needed */
        char b[96];
        operand2_expr(b, sizeof b, a, i, imm);
        if (op == 2 || op == 10 || op == 4 || op == 11) {   /* SUBS CMP ADDS CMN: carry and overflow in 32 bits */
            bool sub = op == 2 || op == 10;
            out(e, "        x_ = %s; y_ = %s; res_ = x_ %c y_;\n", ra, b, sub ? '-' : '+');
            if (write) out(e, "        c->r[%u] = res_;\n", rd);
            out(e, "        c->n = (uint8_t)(res_ >> 31); c->z = res_ == 0; c->c = %s;"
                   " c->v = (uint8_t)((%s(x_ ^ y_) & (x_ ^ res_)) >> 31);\n",
                sub ? "x_ >= y_" : "res_ < x_", sub ? "" : "~");
            return true;
        }
        out(e, "        b_ = %s;\n", b);
    } else if (!imm && (i & 0x10)) {   /* shifted by the bottom byte of Rs (pen_shr: the interpreter's shifter) */
        char vm[32], vs[32];
        reg(vm, sizeof vm, i & 15, a);
        reg(vs, sizeof vs, (i >> 8) & 15, a);
        out(e, "        b_ = pen_shr(%s, %u, %s & 0xFFu, c->c, &sc_);\n", vm, (i >> 5) & 3, vs);
    } else {
        operand2(e, a, i, imm, s && logical);
    }
    if (op != 13 && op != 15) out(e, "        a_ = %s;\n", ra);
    if (logical) {
        static const char *const exprs[16] = {"a_ & b_", "a_ ^ b_", 0, 0, 0, 0, 0, 0, "a_ & b_", "a_ ^ b_", 0, 0,
                                              "a_ | b_", "b_", "a_ & ~b_", "~b_"};
        out(e, "        res_ = %s;\n", exprs[op]);
        if (write) out(e, "        c->r[%u] = res_;\n", rd);
        if (s) out(e, "        c->n = (uint8_t)(res_ >> 31); c->z = res_ == 0; c->c = sc_;\n");
        return true;
    }
    {
        /* x + y + cin, as the interpreter's add_c */
        const char *x, *y, *cin;
        switch (op) {
        case 2: case 10: x = "a_"; y = "~b_"; cin = "1"; break;
        case 3: x = "b_"; y = "~a_"; cin = "1"; break;
        case 4: case 11: x = "a_"; y = "b_"; cin = "0"; break;
        case 5: x = "a_"; y = "b_"; cin = "c->c"; break;
        case 6: x = "a_"; y = "~b_"; cin = "c->c"; break;
        default: x = "b_"; y = "~a_"; cin = "c->c"; break;
        }
        if (s) {
            out(e, "        x_ = %s; y_ = %s;\n        r64_ = (uint64_t)x_ + y_ + %s;\n"
                          "        res_ = (uint32_t)r64_;\n", x, y, cin);
            if (write) out(e, "        c->r[%u] = res_;\n", rd);
            out(e, "        c->n = (uint8_t)(res_ >> 31); c->z = res_ == 0; c->c = (uint8_t)(r64_ >> 32);"
                          " c->v = (uint8_t)(((~(x_ ^ y_)) & (x_ ^ res_)) >> 31);\n");
        } else if (write) {
            out(e, "        c->r[%u] = (uint32_t)(%s + %s + %s);\n", rd, x, y, cin);
        }
        return true;
    }
}

/* fault while accessing ad_: as the interpreter, the instruction doesn't count and pc points at it */
static void fault(emitter *e, uint32_t a, uint32_t i, const char *ind)
{
    flush_steps(e, (int)e->pending - 1, ind);   /* the instructions before this one ran; this one didn't */
    /* the rest is shared by the function (fault_, before its exit): this path is in every access */
    out(e, "%sc->pc = 0x%08Xu; c->stop_insn = 0x%08Xu; goto fault_;\n", ind, a, i);
}

/* The address of a load or store without writeback, straight into ad_ (no base_/off_/ea_ chain). */
static void direct_addr(emitter *e, const char *rb, bool u, const char *off)
{
    if (!strcmp(off, "0x00000000u")) out(e, "        ad_ = %s;\n", rb);
    else out(e, "        ad_ = %s %c %s;\n", rb, u ? '+' : '-', off);
}

static bool emit_ls(emitter *e, uint32_t a, uint32_t i, bool regoff)
{
    bool p = (i >> 24) & 1, u = (i >> 23) & 1, b = (i >> 22) & 1, w = (i >> 21) & 1, l = (i >> 20) & 1;
    uint32_t rn = (i >> 16) & 15, rt = (i >> 12) & 15;
    bool wb = !p || w;
    char rb[32], rv[32];
    reg(rb, sizeof rb, rn, a);
    if (!wb) {
        char off[96];
        const char *mem = b ? "M[ad_]" : "*(uint32_t *)(M + ad_)";
        if (regoff) operand2_expr(off, sizeof off, a, i & ~0x10u, false);
        else snprintf(off, sizeof off, "0x%08Xu", i & 0xFFF);
        direct_addr(e, rb, u, off);
        out(e, "        if (!OKN(ad_, %d, %d)) {\n", b ? 1 : 4, l ? 1 : 2);
        fault(e, a, i, "            ");
        if (!l) {
            reg(rv, sizeof rv, rt, a);
            out(e, "        }\n        %s = %s%s;\n", mem, b ? "(uint8_t)" : "", rv);
        } else if (rt == 15) {
            out(e, "        }\n        v_ = %s;\n        BXW(v_); return A32_OK;\n", mem);
        } else {
            out(e, "        }\n        c->r[%u] = %s;\n", rt, mem);
        }
        return true;
    }
    if (regoff) {
        operand2(e, a, i & ~0x10u, false, false);   /* the same shifter (RRX uses the carry) */
        out(e, "        off_ = b_;\n");
    } else {
        out(e, "        off_ = 0x%03Xu;\n", i & 0xFFF);
    }
    out(e, "        base_ = %s; ea_ = base_ %c off_; ad_ = %s;\n", rb, u ? '+' : '-', p ? "ea_" : "base_");
    if (l) {
        out(e, "        if (!OKN(ad_, %d, 1)) {\n", b ? 1 : 4);
        fault(e, a, i, "            ");
        out(e, "        }\n        v_ = %s;\n", b ? "M[ad_]" : "*(uint32_t *)(M + ad_)");
        if (wb) out(e, "        c->r[%u] = ea_;\n", rn);
        if (rt == 15) out(e, "        BXW(v_); return A32_OK;\n");
        else out(e, "        c->r[%u] = v_;\n", rt);
    } else {
        reg(rv, sizeof rv, rt, a);
        out(e, "        v_ = %s;\n        if (!OKN(ad_, %d, 2)) {\n", rv, b ? 1 : 4);
        fault(e, a, i, "            ");
        out(e, "        }\n        %s = %s;\n", b ? "M[ad_]" : "*(uint32_t *)(M + ad_)", b ? "(uint8_t)v_" : "v_");
        if (wb) out(e, "        c->r[%u] = ea_;\n", rn);
    }
    return true;
}

/* LDRH STRH LDRSB LDRSH LDRD STRD */
static bool emit_extra_ls(emitter *e, uint32_t a, uint32_t i)
{
    bool p = (i >> 24) & 1, u = (i >> 23) & 1, w = (i >> 21) & 1, l = (i >> 20) & 1;
    uint32_t rn = (i >> 16) & 15, rt = (i >> 12) & 15, op2 = (i >> 5) & 3;
    bool wb = !p || w;
    char rb[32], rm[32], rv[32];
    reg(rb, sizeof rb, rn, a);
    if (!wb) {
        char off[32];
        if (i & (1u << 22)) snprintf(off, sizeof off, "0x%08Xu", ((i >> 4) & 0xF0) | (i & 15));
        else reg(off, sizeof off, i & 15, a);
        direct_addr(e, rb, u, off);
    } else {
        if (i & (1u << 22)) out(e, "        off_ = 0x%02Xu;\n", ((i >> 4) & 0xF0) | (i & 15));
        else { reg(rm, sizeof rm, i & 15, a); out(e, "        off_ = %s;\n", rm); }
        out(e, "        base_ = %s; ea_ = base_ %c off_; ad_ = %s;\n", rb, u ? '+' : '-', p ? "ea_" : "base_");
    }
    if (op2 == 1 || l) {
        if (l) {
            int n = op2 == 2 ? 1 : 2;
            const char *rd_expr = op2 == 1 ? "*(uint16_t *)(M + ad_)" : op2 == 3 ? "(uint32_t)(int32_t)*(int16_t *)(M + ad_)"
                                                                       : "(uint32_t)(int32_t)*(int8_t *)(M + ad_)";
            out(e, "        if (!OKN(ad_, %d, 1)) {\n", n);
            fault(e, a, i, "            ");
            if (!wb) {
                out(e, "        }\n        c->r[%u] = %s;\n", rt, rd_expr);
                return true;
            }
            out(e, "        }\n        v_ = %s;\n", rd_expr);
            out(e, "        c->r[%u] = ea_;\n", rn);
            out(e, "        c->r[%u] = v_;\n", rt);
            return true;
        }
        /* STRH */
        reg(rv, sizeof rv, rt, a);
        out(e, "        h_ = (uint16_t)%s;\n        if (!OKN(ad_, 2, 2)) {\n", rv);
        fault(e, a, i, "            ");
        out(e, "        }\n        *(uint16_t *)(M + ad_) = h_;\n");
        if (wb) out(e, "        c->r[%u] = ea_;\n", rn);
        return true;
    }
    return false;
}

static bool emit_ldrd_strd(emitter *e, uint32_t a, uint32_t i)
{
    bool p = (i >> 24) & 1, u = (i >> 23) & 1, w = (i >> 21) & 1, l = ((i >> 5) & 3) == 2;   /* LDRD has L clear */
    uint32_t rn = (i >> 16) & 15, rt = (i >> 12) & 15;
    bool wb = !p || w;
    char rb[32], rm[32], r0[32], r1[32];
    if (rt & 1) return undef(e);      /* (the interpreter: an odd register is undefined) */
    reg(rb, sizeof rb, rn, a);
    if (i & (1u << 22)) out(e, "        off_ = 0x%02Xu;\n", ((i >> 4) & 0xF0) | (i & 15));
    else { reg(rm, sizeof rm, i & 15, a); out(e, "        off_ = %s;\n", rm); }
    out(e, "        base_ = %s; ea_ = base_ %c off_; ad_ = %s;\n", rb, u ? '+' : '-', p ? "ea_" : "base_");
    if (l) {
        out(e, "        if (!OKN(ad_, 8, 1)) {\n");
        fault(e, a, i, "            ");
        out(e, "        }\n        v0_ = *(uint32_t *)(M + ad_); v1_ = *(uint32_t *)(M + ad_ + 4);\n");
        if (wb) out(e, "        c->r[%u] = ea_;\n", rn);
        if (rt == 14) {   /* into lr and pc: a branch */
            out(e, "        c->r[14] = v0_;\n");
            leave_bx(e, "v1_");
        } else {
            out(e, "        c->r[%u] = v0_; c->r[%u] = v1_;\n", rt, rt + 1);
        }
    } else {
        reg(r0, sizeof r0, rt, a);
        reg(r1, sizeof r1, rt + 1, a);
        out(e, "        v0_ = %s; v1_ = %s;\n        if (!OKN(ad_, 8, 2)) {\n", r0, r1);
        fault(e, a, i, "            ");
        out(e, "        }\n        *(uint32_t *)(M + ad_) = v0_; *(uint32_t *)(M + ad_ + 4) = v1_;\n");
        if (wb) out(e, "        c->r[%u] = ea_;\n", rn);
    }
    return true;
}

static bool emit_ldm(emitter *e, uint32_t a, uint32_t i)
{
    bool p = (i >> 24) & 1, u = (i >> 23) & 1, w = (i >> 21) & 1, l = (i >> 20) & 1;
    uint32_t rn = (i >> 16) & 15, list = i & 0xFFFF, n = 0, k = 0;
    char rb[32];
    if (i & (1u << 22)) return undef(e);   /* user-bank / exception-return forms */
    for (uint32_t r = 0; r < 16; r++) n += list >> r & 1;
    reg(rb, sizeof rb, rn, a);
    out(e, "        base_ = %s;\n", rb);
    if (u) out(e, "        ad_ = base_ + %u; wb_ = base_ + %u;\n", p ? 4 : 0, 4 * n);
    else out(e, "        ad_ = base_ - %u; wb_ = base_ - %u;\n", 4 * n - (p ? 0 : 4), 4 * n);
    if (!n)   /* no registers: the interpreter's check of 0 bytes passes only at address 0 */
        out(e, "        if (!(ad_ == 0 && (pen_P[0] & %d) && (pen_P[0xFFFFF] & %d))) {\n", l ? 1 : 2, l ? 1 : 2);
    else
        out(e, "        if (!OKN(ad_, %u, %d)) {\n", 4 * n, l ? 1 : 2);
    fault(e, a, i, "            ");
    out(e, "        }\n        p_ = (uint32_t *)(M + ad_);\n");
    if (l) {
        if (w) out(e, "        c->r[%u] = wb_;\n", rn);
        for (uint32_t r = 0; r < 16; r++) {
            if (!(list >> r & 1)) continue;
            if (r == 15) out(e, "        BXW(p_[%u]); return A32_OK;\n", k);
            else out(e, "        c->r[%u] = p_[%u];\n", r, k);
            k++;
        }
    } else {
        for (uint32_t r = 0; r < 16; r++) {
            char rv[32];
            if (!(list >> r & 1)) continue;
            reg(rv, sizeof rv, r, a);
            out(e, "        p_[%u] = %s;\n", k++, rv);
        }
        if (w) out(e, "        c->r[%u] = wb_;\n", rn);
    }
    return true;
}

static bool emit_mul(emitter *e, uint32_t i)
{
    uint32_t op = (i >> 21) & 7, s = (i >> 20) & 1;
    uint32_t hi = (i >> 16) & 15, lo = (i >> 12) & 15;
    char rn[32], rm[32], rl[32], rh[32];
    reg(rn, sizeof rn, i & 15, e->ca);
    reg(rm, sizeof rm, (i >> 8) & 15, e->ca);
    reg(rl, sizeof rl, lo, e->ca);
    reg(rh, sizeof rh, hi, e->ca);
    out(e, "        x_ = %s; y_ = %s;\n", rn, rm);
    switch (op) {
    case 0: case 1:   /* MUL MLA */
        if (op) out(e, "        res_ = x_ * y_ + %s;\n", rl);
        else out(e, "        res_ = x_ * y_;\n");
        out(e, "        c->r[%u] = res_;\n", hi);
        if (s) out(e, "        c->n = (uint8_t)(res_ >> 31); c->z = res_ == 0;\n");
        return true;
    case 2:           /* UMAAL (no flags) */
        out(e, "        r64_ = (uint64_t)x_ * y_ + %s + %s;\n", rl, rh);
        out(e, "        c->r[%u] = (uint32_t)r64_; c->r[%u] = (uint32_t)(r64_ >> 32);\n", lo, hi);
        return true;
    case 3:           /* MLS (no flags) */
        out(e, "        c->r[%u] = %s - x_ * y_;\n", hi, rl);
        return true;
    default:          /* UMULL UMLAL SMULL SMLAL */
        if (op & 2) out(e, "        r64_ = (uint64_t)((int64_t)(int32_t)x_ * (int32_t)y_);\n");
        else out(e, "        r64_ = (uint64_t)x_ * y_;\n");
        if (op & 1) out(e, "        r64_ += (uint64_t)%s << 32 | %s;\n", rh, rl);
        out(e, "        c->r[%u] = (uint32_t)r64_; c->r[%u] = (uint32_t)(r64_ >> 32);\n", lo, hi);
        if (s) out(e, "        c->n = (uint8_t)(r64_ >> 63); c->z = r64_ == 0;\n");
        return true;
    }
}

/* SWP / SWPB, LDREX STREX (every size), LDAEX STLEX, LDA STL: the reservation kept in a32_cpu as the
   interpreter keeps it; the compare-and-swap and the fences through the runtime. */
static bool emit_sync(emitter *e, uint32_t a, uint32_t i)
{
    static const unsigned sizes[4] = {4, 8, 1, 2};
    static const char *const lds[4] = {"*(uint32_t *)(M + ad_)", "*(uint64_t *)(M + ad_)", "M[ad_]", "*(uint16_t *)(M + ad_)"};
    static const char *const sts[4] = {"*(uint32_t *)(M + ad_) = v_", "", "M[ad_] = (uint8_t)v_", "*(uint16_t *)(M + ad_) = (uint16_t)v_"};
    uint32_t rn = (i >> 16) & 15, rt = (i >> 12) & 15, t = i & 15, kind = (i >> 8) & 3, sz = (i >> 21) & 3;
    unsigned size = sizes[sz];
    bool l = (i >> 20) & 1;
    char rb[32], rv[32], rv1[32];
    reg(rb, sizeof rb, rn, a);
    reg(rv, sizeof rv, t, a);
    if (!(i & (1u << 23))) {   /* SWP / SWPB: read and write allowed, then the swap */
        bool byte = (i >> 22) & 1;
        out(e, "        ad_ = %s; v_ = %s;\n        if (!OKN(ad_, %u, 1) || !OKN(ad_, %u, 2)) {\n", rb, rv, byte ? 1 : 4, byte ? 1 : 4);
        fault(e, a, i, "            ");
        if (byte) out(e, "        }\n        v0_ = M[ad_]; M[ad_] = (uint8_t)v_;\n        c->r[%u] = v0_;\n", rt);
        else out(e, "        }\n        v0_ = *(uint32_t *)(M + ad_); *(uint32_t *)(M + ad_) = v_;\n        c->r[%u] = v0_;\n", rt);
        return true;
    }
    if (size == 8 && kind != 0 && (((l ? rt : t) & 1) || (l ? rt : t) == 14)) return undef(e);
    out(e, "        ad_ = %s;\n", rb);
    if (kind == 0) {   /* LDA STL (and byte, halfword): ordered, not exclusive */
        if (size == 8) return undef(e);
        out(e, "        pen_RT->fence();\n");
        if (l) {
            out(e, "        if (!OKN(ad_, %u, 1)) {\n", size);
            fault(e, a, i, "            ");
            out(e, "        }\n        c->r[%u] = (uint32_t)%s;\n", rt, lds[sz]);
        } else {
            out(e, "        v_ = %s;\n        if (!OKN(ad_, %u, 2)) {\n", rv, size);
            fault(e, a, i, "            ");
            out(e, "        }\n        %s;\n", sts[sz]);
        }
        out(e, "        pen_RT->fence();\n");
        return true;
    }
    if (kind == 2) out(e, "        pen_RT->fence();\n");   /* LDAEX / STLEX */
    if (l) {
        out(e, "        if (!OKN(ad_, %u, 1)) {\n", size);
        fault(e, a, i, "            ");
        out(e, "        }\n        r64_ = (uint64_t)%s;\n"
               "        c->excl_addr = ad_; c->excl_valid = 1; c->excl_val = r64_;\n", lds[sz]);
        if (size == 8) out(e, "        c->r[%u] = (uint32_t)r64_; c->r[%u] = (uint32_t)(r64_ >> 32);\n", rt, rt + 1);
        else out(e, "        c->r[%u] = (uint32_t)r64_;\n", rt);
        return true;
    }
    reg(rv1, sizeof rv1, (t + 1) & 15, a);
    if (size == 8) out(e, "        r64_ = (uint64_t)%s << 32 | %s;\n", rv1, rv);
    else out(e, "        r64_ = %s;\n", rv);
    out(e, "        if (!OKN(ad_, %u, 2)) {\n", size);
    fault(e, a, i, "            ");
    out(e, "        }\n        res_ = c->excl_valid && c->excl_addr == ad_ && pen_RT->cas(ad_, %u, c->excl_val, r64_);\n"
           "        c->excl_valid = 0;\n        c->r[%u] = res_ ? 0u : 1u;\n", size, rt);
    return true;
}

/* VFP register numbers, as the interpreter decodes them */
static uint32_t vd_s(uint32_t i) { return ((i >> 11) & 0x1E) | ((i >> 22) & 1); }
static uint32_t vd_d(uint32_t i) { return ((i >> 18) & 0x10) | ((i >> 12) & 15); }
static uint32_t vn_s(uint32_t i) { return ((i >> 15) & 0x1E) | ((i >> 7) & 1); }
static uint32_t vm_s(uint32_t i) { return ((i << 1) & 0x1E) | ((i >> 5) & 1); }
static uint32_t vm_d(uint32_t i) { return ((i >> 1) & 0x10) | (i & 15); }
static uint32_t vn_d(uint32_t i) { return ((i >> 3) & 0x10) | ((i >> 16) & 15); }

/* VFP arithmetic, written as the interpreter writes it (FOP: the same C expression, single precision
   in float, double in double): VMLA VMLS VNMLA VNMLS VMUL VNMUL VADD VSUB VDIV, VNEG and VABS (the
   sign bit), VCMP and VCMPE; the fused multiply-adds and VSQRT through the runtime (the interpreter's
   own C library functions); VCVT between single and double, from integers, and to integers rounding
   toward zero; VCVTR and VRINTR/Z/X through the runtime's a32_round (the FPSCR's rounding as the
   interpreter does it); VMOV immediate. Fixed point stays interpreted. */
static bool emit_vfp_arith(emitter *e, uint32_t i)
{
    bool dp = (i >> 8) & 1, op6 = (i >> 6) & 1;
    uint32_t opc1 = ((i >> 21) & 4) | ((i >> 20) & 3);
    uint32_t d = dp ? vd_d(i) : vd_s(i), n = dp ? vn_d(i) : vn_s(i), m = dp ? vm_d(i) : vm_s(i);
    const char *expr = NULL, *t = dp ? "double" : "float", *arr = dp ? "df" : "f";
    /* the product goes through a variable of the operation's type: TinyCC computes float expressions
       in more precision than float, and the interpreter's compiler rounds the product first */
    switch (opc1) {
    case 0: expr = op6 ? "x_f - p_f" : "x_f + p_f"; break;
    case 1: expr = op6 ? "-x_f - p_f" : "-x_f + p_f"; break;
    case 2: expr = op6 ? "-p_f" : "p_f"; break;
    case 3: expr = op6 ? "a_f - b_f" : "a_f + b_f"; break;
    case 4: if (!op6) expr = "a_f / b_f"; break;
    default: break;
    }
    if (expr) {
        out(e, "        { %s a_f = c->vfp.%s[%u], b_f = c->vfp.%s[%u], x_f = c->vfp.%s[%u], p_f = a_f * b_f;"
               " (void)a_f; (void)b_f; (void)x_f; (void)p_f;\n", t, arr, n, arr, m, arr, d);
        out(e, "          c->vfp.%s[%u] = (%s)(%s); }\n", arr, d, t, expr);
        return true;
    }
    if (opc1 == 5 || opc1 == 6) {   /* VFNMA VFNMS (5), VFMA VFMS (6) */
        out(e, "        { %s a_f = c->vfp.%s[%u], b_f = c->vfp.%s[%u], x_f = c->vfp.%s[%u];\n", t, arr, n, arr, m, arr, d);
        out(e, "          c->vfp.%s[%u] = pen_RT->%s(%sa_f, b_f, %sx_f); }\n", arr, d, dp ? "fma" : "fmaf", op6 ? "-" : "",
            opc1 == 5 ? "-" : "");
        return true;
    }
    if (opc1 == 7 && !op6) {   /* VMOV immediate: the constant is known here */
        uint32_t imm = ((i >> 12) & 0xF0) | (i & 15), a7 = imm >> 7, b6 = (imm >> 6) & 1, cdefgh = imm & 0x3F;
        if (dp)
            out(e, "        c->vfp.d[%u] = 0x%016llXull;\n", d, (unsigned long long)((uint64_t)a7 << 63 | (uint64_t)(b6 ^ 1) << 62 |
                                                                                (uint64_t)(b6 ? 0xFF : 0) << 54 | (uint64_t)cdefgh << 48));
        else
            out(e, "        c->vfp.s[%u] = 0x%08Xu;\n", d, a7 << 31 | (b6 ^ 1) << 30 | (b6 ? 0x1Fu : 0) << 25 | cdefgh << 19);
        return true;
    }
    if (opc1 != 7) return false;
    {
        uint32_t opc2 = (i >> 16) & 15;
        bool op7 = (i >> 7) & 1;
        if (opc2 == 1 && op7) {   /* VSQRT */
            if (dp) out(e, "        c->vfp.df[%u] = pen_RT->sqrt(c->vfp.df[%u]);\n", d, m);
            else out(e, "        c->vfp.f[%u] = (float)pen_RT->sqrt((double)c->vfp.f[%u]);\n", d, m);
            return true;
        }
        if (opc2 == 7 && op7) {   /* VCVT between single and double */
            if (dp) out(e, "        c->vfp.f[%u] = (float)c->vfp.df[%u];\n", vd_s(i), m);
            else out(e, "        c->vfp.df[%u] = (double)c->vfp.f[%u];\n", vd_d(i), m);
            return true;
        }
        if (opc2 == 8) {   /* VCVT from an integer in Sm */
            out(e, "        { double r_f = %sc->vfp.s[%u];\n", op7 ? "(double)(int32_t)" : "(double)", vm_s(i));
            if (dp) out(e, "          c->vfp.df[%u] = r_f; }\n", d);
            else out(e, "          c->vfp.f[%u] = (float)r_f; }\n", d);
            return true;
        }
        if ((opc2 == 12 || opc2 == 13) && op7) {   /* VCVT to an integer in Sd, toward zero */
            out(e, "        c->vfp.s[%u] = %s((double)c->vfp.%s[%u]);\n", vd_s(i), (opc2 & 1) ? "pen_f2s" : "pen_f2u", arr, m);
            return true;
        }
        if (opc2 == 12 || opc2 == 13) {   /* VCVTR: rounded in the FPSCR's mode first (the interpreter's a32_round) */
            out(e, "        c->vfp.s[%u] = %s(pen_RT->round((double)c->vfp.%s[%u], (c->fpscr >> 22) & 3));\n", vd_s(i),
                (opc2 & 1) ? "pen_f2s" : "pen_f2u", arr, m);
            return true;
        }
        if (opc2 == 6 || (opc2 == 7 && !op7)) {   /* VRINTZ (6, op7), VRINTR (6), VRINTX (7): an integral float */
            const char *mode = (opc2 == 6 && op7) ? "3u" : "(c->fpscr >> 22) & 3";
            if (dp) out(e, "        c->vfp.df[%u] = pen_RT->round(c->vfp.df[%u], %s);\n", d, m, mode);
            else out(e, "        c->vfp.f[%u] = (float)pen_RT->round((double)c->vfp.f[%u], %s);\n", d, m, mode);
            return true;
        }
        if (opc2 == 0 && op7) {   /* VABS */
            if (dp) out(e, "        c->vfp.d[%u] = c->vfp.d[%u] & 0x7FFFFFFFFFFFFFFFull;\n", d, m);
            else out(e, "        c->vfp.s[%u] = c->vfp.s[%u] & 0x7FFFFFFFu;\n", d, m);
            return true;
        }
        if (opc2 == 1 && !op7) {   /* VNEG */
            if (dp) out(e, "        c->vfp.d[%u] = c->vfp.d[%u] ^ 0x8000000000000000ull;\n", d, m);
            else out(e, "        c->vfp.s[%u] = c->vfp.s[%u] ^ 0x80000000u;\n", d, m);
            return true;
        }
        if (opc2 == 4 || opc2 == 5) {   /* VCMP(E) with a register, or with zero */
            if (opc2 == 4) out(e, "        { double a_f = c->vfp.%s[%u], b_f = c->vfp.%s[%u];\n", arr, d, arr, m);
            else out(e, "        { double a_f = c->vfp.%s[%u], b_f = 0.0;\n", arr, d);
            out(e, "          if (a_f != a_f || b_f != b_f) { c->fn = 0; c->fz = 0; c->fc = 1; c->fv = 1; }\n"
                   "          else if (a_f == b_f) { c->fn = 0; c->fz = 1; c->fc = 1; c->fv = 0; }\n"
                   "          else if (a_f < b_f) { c->fn = 1; c->fz = 0; c->fc = 0; c->fv = 0; }\n"
                   "          else { c->fn = 0; c->fz = 0; c->fc = 1; c->fv = 0; } }\n");
            return true;
        }
    }
    return false;
}

/* CP15 register transfers as the interpreter has them: the thread registers, CNTFRQ, the barriers */
static bool emit_cp15(emitter *e, uint32_t a, uint32_t i)
{
    uint32_t opc1 = (i >> 21) & 7, crn = (i >> 16) & 15, rt = (i >> 12) & 15, crm = i & 15, opc2 = (i >> 5) & 7;
    bool l = (i >> 20) & 1;
    char v[32];
    reg(v, sizeof v, rt, a);
    if (crn == 13 && opc1 == 0 && crm == 0 && (opc2 == 2 || opc2 == 3)) {
        if (l) out(e, "        c->r[%u] = c->%s;\n", rt, opc2 == 2 ? "tpidrurw" : "tpidruro");
        else if (opc2 == 2) out(e, "        c->tpidrurw = %s;\n", v);
        else return undef(e);
        return true;
    }
    if (crn == 14 && opc1 == 0 && crm == 0 && opc2 == 0 && l) {   /* CNTFRQ */
        out(e, "        c->r[%u] = 19200000u;\n", rt);
        return true;
    }
    if (crn == 7 && opc1 == 0 && !l && ((crm == 10 && (opc2 == 4 || opc2 == 5)) || (crm == 5 && opc2 == 4))) {
        out(e, "        pen_RT->fence();\n");   /* old-style DSB / DMB / ISB */
        return true;
    }
    return undef(e);
}

/* VMOV between core and VFP registers, VMRS / VMSR, VDUP from a core register (exec_vfp_rt) */
static bool emit_vfp_rt(emitter *e, uint32_t a, uint32_t i)
{
    uint32_t rt = (i >> 12) & 15;
    bool l = (i >> 20) & 1;
    char v[32];
    reg(v, sizeof v, rt, a);
    if (!(i & 0x100)) {
        uint32_t opc = (i >> 21) & 7;
        if (opc == 0) {   /* VMOV core <-> single */
            if (l) out(e, "        c->r[%u] = c->vfp.s[%u];\n", rt, vn_s(i));
            else out(e, "        c->vfp.s[%u] = %s;\n", vn_s(i), v);
            return true;
        }
        if (opc == 7) {
            uint32_t r = (i >> 16) & 15;
            const char *val;
            if (!l) {   /* VMSR: only the FPSCR can be written */
                if (r == 1)
                    out(e, "        v_ = %s; c->fpscr = v_ & 0x0FFFFFFFu; c->fn = (uint8_t)(v_ >> 31 & 1); c->fz = (uint8_t)(v_ >> 30 & 1);"
                           " c->fc = (uint8_t)(v_ >> 29 & 1); c->fv = (uint8_t)(v_ >> 28 & 1);\n", v);
                return true;
            }
            switch (r) {
            case 0: val = "0x41034070u"; break;   /* FPSID */
            case 1: val = "((c->fpscr & 0x0FFFFFFFu) | (uint32_t)c->fn << 31 | (uint32_t)c->fz << 30 | (uint32_t)c->fc << 29 | (uint32_t)c->fv << 28)"; break;
            case 6: val = "0x11000011u"; break;   /* MVFR1 */
            case 7: val = "0x10110222u"; break;   /* MVFR0 */
            case 8: val = "0x40000000u"; break;   /* FPEXC */
            default: return undef(e);
            }
            if (rt == 15) out(e, "        c->n = c->fn; c->z = c->fz; c->c = c->fc; c->v = c->fv;\n");
            else out(e, "        c->r[%u] = %s;\n", rt, val);
            return true;
        }
        return undef(e);
    }
    {
        uint32_t dreg = ((i >> 3) & 0x10) | ((i >> 16) & 15), opc1 = (i >> 21) & 3, opc2 = (i >> 5) & 3, size, ix;
        unsigned long long lane;
        unsigned sh;
        if (!l && (i & (1u << 23))) {   /* VDUP (core) */
            bool b = (i >> 22) & 1, el = (i >> 5) & 1, q = (i >> 21) & 1;
            if (q && (dreg & 1)) return undef(e);
            if (b) out(e, "        r64_ = 0x0101010101010101ull * (%s & 0xFFu);\n", v);
            else if (el) out(e, "        r64_ = 0x0001000100010001ull * (%s & 0xFFFFu);\n", v);
            else out(e, "        r64_ = (uint64_t)%s << 32 | %s;\n", v, v);
            out(e, "        c->vfp.d[%u] = r64_;\n", dreg);
            if (q) out(e, "        c->vfp.d[%u] = r64_;\n", dreg + 1);
            return true;
        }
        if (opc1 & 2) { size = 8; ix = ((opc1 & 1) << 2) | opc2; }
        else if (opc2 & 1) { size = 16; ix = ((opc1 & 1) << 1) | (opc2 >> 1); }
        else if (opc2 == 0) { size = 32; ix = opc1 & 1; }
        else return undef(e);
        lane = size == 32 ? 0xFFFFFFFFull : ((1ull << size) - 1);
        sh = ix * size;
        if (!l)
            out(e, "        c->vfp.d[%u] = (c->vfp.d[%u] & 0x%016llXull) | (((uint64_t)%s & 0x%llXull) << %u);\n",
                dreg, dreg, ~(lane << sh), v, lane, sh);
        else if (!(i & (1u << 23)) && size < 32)
            out(e, "        c->r[%u] = (uint32_t)(int32_t)(int%u_t)(c->vfp.d[%u] >> %u);\n", rt, size, dreg, sh);
        else
            out(e, "        c->r[%u] = (uint32_t)((c->vfp.d[%u] >> %u) & 0x%llXull);\n", rt, dreg, sh, lane);
        return true;
    }
}

/* VFP data processing (exec_vfp_dp): the arithmetic, VMOV register, fixed point in place */
static bool emit_vfp_dp(emitter *e, uint32_t i)
{
    bool dp = (i >> 8) & 1, op7 = (i >> 7) & 1;
    uint32_t opc1 = ((i >> 21) & 4) | ((i >> 20) & 3), opc2 = (i >> 16) & 15;
    if (emit_vfp_arith(e, i)) return true;
    if (opc1 != 7 || !((i >> 6) & 1)) return undef(e);   /* VDIV with op6 */
    if (opc2 == 0 && !op7) {   /* VMOV register */
        if (dp) out(e, "        c->vfp.df[%u] = (double)(c->vfp.df[%u]);\n", vd_d(i), vm_d(i));
        else out(e, "        c->vfp.f[%u] = (float)(c->vfp.f[%u]);\n", vd_s(i), vm_s(i));
        return true;
    }
    if (opc2 == 10 || opc2 == 11 || opc2 == 14 || opc2 == 15) {   /* float <-> fixed point, in place */
        bool to_fixed = (opc2 >> 2) & 1, uns = opc2 & 1;
        uint32_t size = op7 ? 32 : 16, imm = ((i & 15) << 1) | ((i >> 5) & 1), d = dp ? vd_d(i) : vd_s(i);
        double scale = ldexp(1.0, (int)size - (int)imm);   /* a power of two: exact in %.17g */
        if (to_fixed) {
            out(e, "        { double v_f = %sc->vfp.%s[%u] * %.17g; uint32_t r_ = %s(v_f);\n", dp ? "" : "(double)", dp ? "df" : "f", d, scale,
                uns ? "pen_f2u" : "pen_f2s");
            if (size == 16) {
                if (uns) out(e, "          r_ = v_f >= 65535.0 ? 0xFFFFu : r_ & 0xFFFFu;\n");
                else out(e, "          r_ = (uint32_t)(uint16_t)(int16_t)(v_f >= 32767.0 ? 32767 : v_f <= -32768.0 ? -32768 : (int32_t)r_);\n");
            }
            if (dp) out(e, "          c->vfp.d[%u] = r_; }\n", d);
            else out(e, "          c->vfp.s[%u] = r_; }\n", d);
        } else {
            const char *raw = dp ? "(uint32_t)c->vfp.d" : "c->vfp.s";
            if (size == 16) out(e, "        { double v_f = %s(%s[%u]);\n", uns ? "(double)(uint16_t)" : "(double)(int16_t)", raw, d);
            else out(e, "        { double v_f = %s(%s[%u]);\n", uns ? "(double)" : "(double)(int32_t)", raw, d);
            out(e, "          v_f = v_f / %.17g;\n", scale);
            if (dp) out(e, "          c->vfp.df[%u] = v_f; }\n", d);
            else out(e, "          c->vfp.f[%u] = (float)v_f; }\n", d);
        }
        return true;
    }
    return undef(e);
}

/* ARMv8 VFP with cond = 1111: VSEL, VMAXNM / VMINNM, VRINTA/N/P/M, VCVTA/N/P/M */
static bool emit_vfp_v8(emitter *e, uint32_t i)
{
    bool dp = (i >> 8) & 1;
    uint32_t d = dp ? vd_d(i) : vd_s(i), n = dp ? vn_d(i) : vn_s(i), m = dp ? vm_d(i) : vm_s(i);
    if (!(i & (1u << 23))) {
        static const char *const take[4] = {"c->z", "c->v", "c->n == c->v", "!c->z && c->n == c->v"};
        if (i & 0x40) return undef(e);
        out(e, "        c->vfp.%s[%u] = c->vfp.%s[(%s) ? %u : %u];\n", dp ? "d" : "s", d, dp ? "d" : "s", take[(i >> 20) & 3], n, m);
        return true;
    }
    if ((i & 0x00B00000) == 0x00800000) {
        uint32_t mn = (i >> 6) & 1;
        if (dp) out(e, "        c->vfp.df[%u] = pen_RT->minmax(c->vfp.df[%u], c->vfp.df[%u], %u);\n", d, n, m, mn);
        else out(e, "        c->vfp.f[%u] = pen_RT->minmaxf(c->vfp.f[%u], c->vfp.f[%u], %u);\n", d, n, m, mn);
        return true;
    }
    if ((i & 0x00BC0040) == 0x00B80040) {
        uint32_t rm = (i >> 16) & 3;
        if (dp) out(e, "        c->vfp.df[%u] = pen_RT->round_rm(c->vfp.df[%u], %u);\n", d, m, rm);
        else out(e, "        c->vfp.f[%u] = (float)pen_RT->round_rm(c->vfp.f[%u], %u);\n", d, m, rm);
        return true;
    }
    if ((i & 0x00BC0040) == 0x00BC0040) {   /* NaN gives 0, out of range saturates (pen_f2s / pen_f2u) */
        uint32_t rm = (i >> 16) & 3;
        out(e, "        c->vfp.s[%u] = %s(pen_RT->round_rm(%s[%u], %u));\n", vd_s(i), (i >> 7) & 1 ? "pen_f2s" : "pen_f2u",
            dp ? "c->vfp.df" : "(double)c->vfp.f", m, rm);
        return true;
    }
    return undef(e);
}

/* Coprocessor classes 6 and 7 (not SVC), as exec_cp_ls and exec_cp */
static bool emit_vfp(emitter *e, uint32_t a, uint32_t i)
{
    uint32_t cp = (i >> 8) & 15;
    if (CLASS(i) == 6) {
        bool p = (i >> 24) & 1, u = (i >> 23) & 1, w = (i >> 21) & 1, l = (i >> 20) & 1, dp = cp & 1;
        uint32_t rn = (i >> 16) & 15, imm8 = i & 0xFF;
        char base[48];
        if ((i & 0x0FE00000) == 0x0C400000) {   /* MCRR / MRRC */
            uint32_t rt = (i >> 12) & 15, rt2 = (i >> 16) & 15;
            char v1[32], v2[32];
            reg(v1, sizeof v1, rt, a);
            reg(v2, sizeof v2, rt2, a);
            if (cp == 15) {   /* the counter */
                if (!(l && (i & 15) == 14 && ((i >> 4) & 15) <= 1)) return undef(e);
                /* the counter comes from the instruction count in deterministic mode: it reads the count
                   the interpreter would (the instructions before this one), so the batch is added for the
                   read and taken back off */
                if (e->pending > 1) out(e, "        c->steps += %u;\n", e->pending - 1);
                out(e, "        r64_ = c->ticks ? c->ticks() : 0; c->r[%u] = (uint32_t)r64_; c->r[%u] = (uint32_t)(r64_ >> 32);\n", rt, rt2);
                if (e->pending > 1) out(e, "        c->steps -= %u;\n", e->pending - 1);
                return true;
            }
            if ((cp & 14) != 10) return undef(e);
            if (i & 0x100) {   /* a double */
                uint32_t m = vm_d(i);
                if (l) out(e, "        c->r[%u] = (uint32_t)c->vfp.d[%u]; c->r[%u] = (uint32_t)(c->vfp.d[%u] >> 32);\n", rt, m, rt2, m);
                else out(e, "        c->vfp.d[%u] = (uint64_t)%s << 32 | %s;\n", m, v2, v1);
            } else {           /* two singles */
                uint32_t m = vm_s(i);
                if (m == 63) return undef(e);
                if (l) out(e, "        c->r[%u] = c->vfp.s[%u]; c->r[%u] = c->vfp.s[%u];\n", rt, m, rt2, m + 1);
                else out(e, "        c->vfp.s[%u] = %s; c->vfp.s[%u] = %s;\n", m, v1, m + 1, v2);
            }
            return true;
        }
        if ((cp & 14) != 10) return undef(e);
        if (rn == 15) snprintf(base, sizeof base, "0x%08Xu", (a + 8) & ~3u);
        else snprintf(base, sizeof base, "c->r[%u]", rn);
        if (p && !w) {   /* VLDR / VSTR */
            out(e, "        base_ = %s; ad_ = base_ %c 0x%Xu;\n", base, u ? '+' : '-', imm8 * 4);
            out(e, "        if (!OKN(ad_, %d, %d)) {\n", dp ? 8 : 4, l ? 1 : 2);
            fault(e, a, i, "            ");
            out(e, "        }\n");
            if (dp) {
                if (l) out(e, "        c->vfp.d[%u] = *(uint64_t *)(M + ad_);\n", vd_d(i));
                else out(e, "        *(uint64_t *)(M + ad_) = c->vfp.d[%u];\n", vd_d(i));
            } else {
                if (l) out(e, "        c->vfp.s[%u] = *(uint32_t *)(M + ad_);\n", vd_s(i));
                else out(e, "        *(uint32_t *)(M + ad_) = c->vfp.s[%u];\n", vd_s(i));
            }
            return true;
        }
        if (p == u) return undef(e);
        {   /* VLDM / VSTM: the registers' bytes are checked (FLDMX's odd word isn't), the writeback is all of them */
            uint32_t bytes = imm8 * 4, count = dp ? imm8 / 2 : imm8, first = dp ? vd_d(i) : vd_s(i);
            if (first + count > (dp ? 32u : 64u) || count == 0) return undef(e);
            out(e, "        base_ = %s; ad_ = base_;\n", base);
            if (!u) out(e, "        ad_ = base_ - 0x%Xu;\n", bytes);
            out(e, "        if (!OKN(ad_, %u, %d)) {\n", count * (dp ? 8 : 4), l ? 1 : 2);
            fault(e, a, i, "            ");
            out(e, "        }\n");
            for (uint32_t k = 0; k < count; k++) {
                if (dp) {
                    if (l) out(e, "        c->vfp.d[%u] = *(uint64_t *)(M + ad_ + %u);\n", first + k, k * 8);
                    else out(e, "        *(uint64_t *)(M + ad_ + %u) = c->vfp.d[%u];\n", k * 8, first + k);
                } else {
                    if (l) out(e, "        c->vfp.s[%u] = *(uint32_t *)(M + ad_ + %u);\n", first + k, k * 4);
                    else out(e, "        *(uint32_t *)(M + ad_ + %u) = c->vfp.s[%u];\n", k * 4, first + k);
                }
            }
            if (w) out(e, "        c->r[%u] = base_ %c 0x%Xu;\n", rn, u ? '+' : '-', bytes);
            return true;
        }
    }
    if ((cp & 14) == 10) return (i & 0x10) ? emit_vfp_rt(e, a, i) : emit_vfp_dp(e, i);
    if (cp == 15 && (i & 0x10)) return emit_cp15(e, a, i);
    return undef(e);
}

/* the interpreter's expand_imm (a32_neon.c) */
static uint64_t neon_imm(uint32_t op, uint32_t cmode, uint64_t imm8)
{
    switch (cmode >> 1) {
    case 0: return imm8 << 32 | imm8;
    case 1: return (imm8 << 8) << 32 | imm8 << 8;
    case 2: return (imm8 << 16) << 32 | imm8 << 16;
    case 3: return (imm8 << 24) << 32 | imm8 << 24;
    case 4: return 0x0001000100010001ull * imm8;
    case 5: return 0x0001000100010001ull * (imm8 << 8);
    case 6: {
        uint64_t v = (cmode & 1) ? (imm8 << 16 | 0xFFFF) : (imm8 << 8 | 0xFF);
        return v << 32 | v;
    }
    default:
        if (!(cmode & 1)) {
            uint64_t v = 0;
            if (!op) return 0x0101010101010101ull * imm8;
            for (int k = 0; k < 8; k++) if (imm8 >> k & 1) v |= 0xFFull << (8 * k);
            return v;
        } else {
            uint64_t a = imm8 >> 7, b = (imm8 >> 6) & 1, cd = imm8 & 0x3F;
            uint64_t f = a << 31 | (b ^ 1) << 30 | (b ? 0x1Full : 0) << 25 | cd << 19;
            return f << 32 | f;
        }
    }
}

/* VMOV VMVN VORR VBIC (immediate) */
static bool emit_neon_imm(emitter *e, uint32_t i)
{
    uint32_t op = (i >> 5) & 1, cmode = (i >> 8) & 15, q = (i >> 6) & 1, d = ((i >> 18) & 0x10) | ((i >> 12) & 15);
    uint64_t imm8 = ((i >> 17) & 0x80) | ((i >> 12) & 0x70) | (i & 15), v = neon_imm(op, cmode, imm8);
    bool orr_bic = (cmode & 1) && cmode < 12;
    if ((q && (d & 1)) || (!orr_bic && cmode == 15 && op)) return undef(e);
    for (uint32_t r = 0; r <= q; r++) {
        if (orr_bic && op) out(e, "        c->vfp.d[%u] &= 0x%016llXull;\n", d + r, (unsigned long long)~v);
        else if (orr_bic) out(e, "        c->vfp.d[%u] |= 0x%016llXull;\n", d + r, (unsigned long long)v);
        else out(e, "        c->vfp.d[%u] = 0x%016llXull;\n", d + r, (unsigned long long)(cmode == 14 && op ? v : op ? ~v : v));
    }
    return true;
}

/* ---- NEON data processing and element / structure loads and stores ----
   Mirrors a32_neon.c: the same decoding and the same undefined encodings (those stay in the
   interpreter, which says so), the lanes unrolled when generating, each element through the
   interpreter's own element operation (neon_ops.h) or, for the simplest, the same expression.
   Sources are copied first (the destination may be one of them), as the interpreter does. */

#define NE_MASK(esz) ((esz) == 64 ? ~0ull : (1ull << (esz)) - 1)

static uint32_t ne_d(uint32_t i) { return ((i >> 18) & 0x10) | ((i >> 12) & 15); }
static uint32_t ne_n(uint32_t i) { return ((i >> 3) & 0x10) | ((i >> 16) & 15); }
static uint32_t ne_m(uint32_t i) { return ((i >> 1) & 0x10) | (i & 15); }

/* element k (esz bits) of the 64-bit C variable v */
static void ne_lane(char *b, size_t cap, const char *v, int esz, int k)
{
    if (esz == 64) snprintf(b, cap, "%s", v);
    else if (!k) snprintf(b, cap, "(%s & 0x%llXull)", v, (unsigned long long)NE_MASK(esz));
    else snprintf(b, cap, "(%s >> %d & 0x%llXull)", v, k * esz, (unsigned long long)NE_MASK(esz));
}

/* w_ into element k of o */
static void ne_put(emitter *e, const char *o, int esz, int k)
{
    if (esz == 64) out(e, "        %s = w_;\n", o);
    else if (!k) out(e, "        %s |= w_ & 0x%llXull;\n", o, (unsigned long long)NE_MASK(esz));
    else out(e, "        %s |= (w_ & 0x%llXull) << %d;\n", o, (unsigned long long)NE_MASK(esz), k * esz);
}

/* the block's locals: n0_ n1_ m0_ m1_ d0_ d1_ (copies of the sources), o0_ o1_ (results), w_ */
static void ne_open(emitter *e, int regs, int nr, int mr, int dr)
{
    out(e, "    { uint64_t o0_ = 0, o1_ = 0, w_");
    for (int r = 0; r < regs; r++) {
        if (nr >= 0) out(e, ", n%d_ = c->vfp.d[%d]", r, nr + r);
        if (mr >= 0) out(e, ", m%d_ = c->vfp.d[%d]", r, mr + r);
        if (dr >= 0) out(e, ", d%d_ = c->vfp.d[%d]", r, dr + r);
    }
    out(e, ";\n");
}

static void ne_close(emitter *e, int regs, uint32_t d)
{
    for (int r = 0; r < regs; r++) out(e, "        c->vfp.d[%u] = o%d_;\n", d + (uint32_t)r, r);
    out(e, "        (void)w_; }\n");
}

static bool ne_three_same(emitter *e, uint32_t i)
{
    uint32_t a = (i >> 8) & 15, b = (i >> 4) & 1, u = (i >> 24) & 1, sz = (i >> 20) & 3;
    uint32_t q = (i >> 6) & 1, d = ne_d(i), n = ne_n(i), m = ne_m(i);
    int regs = q ? 2 : 1, esz = 8 << sz, lanes = 64 / esz;
    char x[64], y[64], z[64], v[8];
    if (q && ((d | n | m) & 1)) return undef(e);
    if (a == 12 && b == 0) {   /* SHA1C SHA1P SHA1M SHA1SU0, SHA256H SHA256H2 SHA256SU1 */
        if (!q || (u && sz == 3)) return undef(e);
        out(e, "        neon_sha3(%uu, &c->vfp.d[%u], &c->vfp.d[%u], &c->vfp.d[%u]);\n", u << 2 | sz, d, n, m);
        return true;
    }

    if (a == 1 && b == 1) {   /* logic */
        static const char *const f[8] = {"n & m", "n & ~m", "n | m", "n | ~m", "n ^ m", "(d & n) | (~d & m)",
                                         "(m & n) | (~m & d)", "(~m & n) | (m & d)"};
        ne_open(e, regs, (int)n, (int)m, (int)d);
        for (int r = 0; r < regs; r++) {
            out(e, "        o%d_ = ", r);
            for (const char *p = f[u << 2 | sz]; *p; p++)   /* n m d stand for this register's copies */
                if (*p == 'n' || *p == 'm' || *p == 'd') out(e, "%c%d_", *p, r);
                else out(e, "%c", *p);
            out(e, ";\n");
        }
        ne_close(e, regs, d);
        return true;
    }
    if (a >= 13 || (a == 12 && b == 1 && !u)) {   /* float */
        uint32_t op = (sz >> 1) & 1, key = a << 4 | b << 3 | u << 2 | op;
        if (sz & 1) return undef(e);
        if ((a == 13 && b == 0 && u && op == 0) || (a == 15 && b == 0 && u)) {   /* pairwise */
            if (q) return undef(e);
            ne_open(e, 1, (int)n, (int)m, -1);
            out(e, "        o0_ = neon_fpair(%u, %u, n0_, n0_ >> 32) | (uint64_t)neon_fpair(%u, %u, m0_, m0_ >> 32) << 32;\n", a, op, a, op);
            ne_close(e, 1, d);
            return true;
        }
        if (!neon_f3_ok(key)) return undef(e);
        ne_open(e, regs, (int)n, (int)m, (int)d);
        for (int r = 0; r < regs; r++)
            out(e, "        o%d_ = neon_f3(0x%X, n%d_, m%d_, d%d_) | (uint64_t)neon_f3(0x%X, n%d_ >> 32, m%d_ >> 32, d%d_ >> 32) << 32;\n",
                r, key, r, r, r, key, r, r, r);
        ne_close(e, regs, d);
        return true;
    }
    if (a == 10 || (a == 11 && b == 1)) {   /* VPMAX VPMIN VPADD (integer, D only) */
        if (q || sz == 3) return undef(e);
        ne_open(e, 1, (int)n, (int)m, -1);
        for (int k = 0; k < lanes; k++) {
            int p = (k % (lanes / 2)) * 2;
            const char *src = k < lanes / 2 ? "n0_" : "m0_";
            ne_lane(x, sizeof x, src, esz, p);
            ne_lane(y, sizeof y, src, esz, p + 1);
            out(e, "        w_ = neon_ipair(%u, %u, %u, %d, %s, %s);\n", a, b, u, esz, x, y);
            ne_put(e, "o0_", esz, k);
        }
        ne_close(e, 1, d);
        return true;
    }
    if (!neon_int3_ok(a << 1 | b, u, esz)) return undef(e);
    ne_open(e, regs, (int)n, (int)m, (int)d);
    for (int r = 0; r < regs; r++) {
        char nv[8], mv[8], dv[8];
        snprintf(nv, sizeof nv, "n%d_", r);
        snprintf(mv, sizeof mv, "m%d_", r);
        snprintf(dv, sizeof dv, "d%d_", r);
        snprintf(v, sizeof v, "o%d_", r);
        for (int k = 0; k < lanes; k++) {
            uint32_t key = a << 1 | b;
            ne_lane(x, sizeof x, nv, esz, k);
            ne_lane(y, sizeof y, mv, esz, k);
            ne_lane(z, sizeof z, dv, esz, k);
            if (key == 16) out(e, "        w_ = %s %c %s;\n", x, u ? '-' : '+', y);
            else if (key == 18) out(e, "        w_ = %s %c %s * %s;\n", z, u ? '-' : '+', x, y);
            else if (key == 19 && !u) out(e, "        w_ = %s * %s;\n", x, y);
            else out(e, "        w_ = neon_int3(c, %u, %u, %d, %s, %s, %s);\n", key, u, esz, x, y, z);
            ne_put(e, v, esz, k);
        }
    }
    ne_close(e, regs, d);
    return true;
}

static bool ne_two_reg_shift(emitter *e, uint32_t i)
{
    uint32_t a = (i >> 8) & 15, u = (i >> 24) & 1, l = (i >> 7) & 1, q = (i >> 6) & 1, imm6 = (i >> 16) & 0x3F;
    uint32_t d = ne_d(i), m = ne_m(i);
    int esz = l ? 64 : (imm6 & 0x20) ? 32 : (imm6 & 0x10) ? 16 : 8;
    int left = l ? (int)imm6 : (int)imm6 - esz, right = l ? 64 - (int)imm6 : esz * 2 - (int)imm6;
    int regs = q ? 2 : 1, lanes = 64 / esz;
    char x[64], z[64], v[8], mv[8], dv[8];

    if (a >= 8 && a <= 10) {
        if (a == 10) {   /* VSHLL / VMOVL: D -> Q */
            if (d & 1 || l) return undef(e);
            ne_open(e, 1, -1, (int)m, -1);
            for (int k = 0; k < lanes; k++) {
                ne_lane(x, sizeof x, "m0_", esz, k);
                if (u) out(e, "        w_ = %s << %d;\n", x, left);
                else out(e, "        w_ = (uint64_t)((int64_t)(%s << %d) >> %d) << %d;\n", x, 64 - esz, 64 - esz, left);
                ne_put(e, k / (lanes / 2) ? "o1_" : "o0_", esz * 2, k % (lanes / 2));
            }
            ne_close(e, 2, d);
            return true;
        }
        if (m & 1 || l) return undef(e);   /* narrowing right shifts: Q -> D */
        ne_open(e, 2, -1, (int)m, -1);
        for (int k = 0; k < lanes; k++) {
            ne_lane(x, sizeof x, k / (lanes / 2) ? "m1_" : "m0_", esz * 2, k % (lanes / 2));
            out(e, "        w_ = neon_shrn(c, %u, %u, %u, %d, %d, %s);\n", a, u, q, esz, 2 * esz - (int)imm6, x);
            ne_put(e, "o0_", esz, k);
        }
        ne_close(e, 1, d);
        return true;
    }
    if (q && ((d | m) & 1)) return undef(e);
    if (a >= 14) {   /* VCVT between float and fixed point */
        if (!(imm6 & 0x20)) return undef(e);
        ne_open(e, regs, -1, (int)m, -1);
        for (int r = 0; r < regs; r++)
            out(e, "        o%d_ = neon_cvt_fixed(%u, %u, %d, (uint32_t)m%d_) | (uint64_t)neon_cvt_fixed(%u, %u, %d, (uint32_t)(m%d_ >> 32)) << 32;\n",
                r, u, a & 1, 64 - (int)imm6, r, u, a & 1, 64 - (int)imm6, r);
        ne_close(e, regs, d);
        return true;
    }
    if (!neon_shimm_ok(a, u)) return undef(e);
    ne_open(e, regs, -1, (int)m, (int)d);
    for (int r = 0; r < regs; r++) {
        snprintf(mv, sizeof mv, "m%d_", r);
        snprintf(dv, sizeof dv, "d%d_", r);
        snprintf(v, sizeof v, "o%d_", r);
        for (int k = 0; k < lanes; k++) {
            ne_lane(x, sizeof x, mv, esz, k);
            ne_lane(z, sizeof z, dv, esz, k);
            if (a == 0 && u) {   /* VSHR.U */
                if (right >= 64) out(e, "        w_ = 0;\n");
                else out(e, "        w_ = %s >> %d;\n", x, right);
            } else if (a == 5 && !u) {   /* VSHL */
                out(e, "        w_ = %s << %d;\n", x, left);
            } else {
                out(e, "        w_ = neon_shimm(c, %u, %u, %d, %d, %d, %s, %s);\n", a, u, esz, left, right, x, z);
            }
            ne_put(e, v, esz, k);
        }
    }
    ne_close(e, regs, d);
    return true;
}

static bool ne_long_or_scalar(emitter *e, uint32_t i)
{
    uint32_t a = (i >> 8) & 15, u = (i >> 24) & 1, sz = (i >> 20) & 3, scalar = (i >> 6) & 1;
    uint32_t d = ne_d(i), n = ne_n(i), m = ne_m(i);
    int esz = 8 << sz, lanes = 64 / esz, wide = esz * 2;
    char x[64], y[64], z[64], s[64], v[8], nv[8], dv[8];

    if (scalar) {
        bool long_op = a == 2 || a == 3 || a == 6 || a == 7 || a == 10 || a == 11;
        uint32_t vm = i & 15, mbit = (i >> 5) & 1;
        if (sz == 0 || sz == 3) return undef(e);
        {   /* the scalar: register Vm & 7 for 16-bit elements */
            char src[24];
            snprintf(src, sizeof src, "c->vfp.d[%u]", esz == 16 ? vm & 7 : vm);
            if (esz == 16) ne_lane(s, sizeof s, src, 16, (int)((mbit << 1) | (vm >> 3)));
            else ne_lane(s, sizeof s, src, 32, (int)mbit);
        }
        if (long_op) {
            if (d & 1) return undef(e);
            out(e, "    { uint64_t sv_ = %s, n0_ = c->vfp.d[%u], o0_ = c->vfp.d[%u], o1_ = c->vfp.d[%u], w_;\n", s, n, d, d + 1);
            for (int k = 0; k < lanes; k++) {
                const char *o = k / (lanes / 2) ? "o1_" : "o0_";
                ne_lane(x, sizeof x, "n0_", esz, k);
                ne_lane(z, sizeof z, o, wide, k % (lanes / 2));
                out(e, "        w_ = neon_scal_long(c, %u, %u, %d, %s, sv_, %s);\n", a, u, esz, x, z);
                out(e, "        %s = (%s & ~0x%llXull) | (w_ & 0x%llXull)", o, o,
                    (unsigned long long)(NE_MASK(wide) << (k % (lanes / 2) * wide)), (unsigned long long)NE_MASK(wide));
                if (k % (lanes / 2)) out(e, " << %d", k % (lanes / 2) * wide);
                out(e, ";\n");
            }
            out(e, "        c->vfp.d[%u] = o0_; c->vfp.d[%u] = o1_; }\n", d, d + 1);
            return true;
        }
        {
            int regs = u ? 2 : 1;
            if (u && ((d | n) & 1)) return undef(e);
            if (!neon_scal_ok(a, esz)) return undef(e);
            /* register by register, as the interpreter (it reads d + 1 and n + 1 after writing d) */
            out(e, "    { uint64_t sv_ = %s, o0_, n0_, d0_, w_;\n", s);
            for (int r = 0; r < regs; r++) {
                out(e, "        n0_ = c->vfp.d[%u]; d0_ = c->vfp.d[%u]; o0_ = 0;\n", n + (uint32_t)r, d + (uint32_t)r);
                for (int k = 0; k < lanes; k++) {
                    ne_lane(x, sizeof x, "n0_", esz, k);
                    ne_lane(z, sizeof z, "d0_", esz, k);
                    out(e, "        w_ = neon_scal(c, %u, %d, %s, sv_, %s);\n", a, esz, x, z);
                    ne_put(e, "o0_", esz, k);
                }
                out(e, "        c->vfp.d[%u] = o0_;\n", d + (uint32_t)r);
            }
            out(e, "    }\n");
            return true;
        }
    }

    if (a == 4 || a == 6) {   /* VADDHN VSUBHN (rounding forms): Q,Q -> D */
        if ((n | m) & 1) return undef(e);
        ne_open(e, 2, (int)n, (int)m, -1);
        for (int k = 0; k < lanes; k++) {
            snprintf(nv, sizeof nv, "n%d_", k / (lanes / 2));
            snprintf(v, sizeof v, "m%d_", k / (lanes / 2));
            ne_lane(x, sizeof x, nv, wide, k % (lanes / 2));
            ne_lane(y, sizeof y, v, wide, k % (lanes / 2));
            out(e, "        w_ = neon_hn(%u, %u, %d, %s, %s);\n", a, u, esz, x, y);
            ne_put(e, "o0_", esz, k);
        }
        ne_close(e, 1, d);
        return true;
    }
    if (d & 1) return undef(e);
    if (!neon_long3_ok(a, esz)) return undef(e);
    /* n0_ n1_ the Q form of n (A 1, 3), m0_ the D form of m, d0_ d1_ the accumulator */
    if ((a == 1 || a == 3) && (n & 1)) return undef(e);   /* (the interpreter would read past the registers) */
    out(e, "    { uint64_t o0_ = 0, o1_ = 0, w_, n0_ = c->vfp.d[%u], n1_ = c->vfp.d[%u], d0_ = c->vfp.d[%u], d1_ = c->vfp.d[%u];\n",
        n, a == 1 || a == 3 ? n + 1 : n, d, d + 1);
    out(e, "        { uint64_t m0_ = c->vfp.d[%u];\n", m);
    for (int k = 0; k < lanes; k++) {
        int hi = k / (lanes / 2), idx = k % (lanes / 2);
        snprintf(nv, sizeof nv, "n%d_", hi);
        snprintf(dv, sizeof dv, "d%d_", hi);
        if (a == 1 || a == 3) ne_lane(x, sizeof x, nv, wide, idx);
        else ne_lane(x, sizeof x, "n0_", esz, k);
        ne_lane(y, sizeof y, "m0_", esz, k);
        ne_lane(z, sizeof z, dv, wide, idx);
        if (u && (a == 0 || a == 1)) out(e, "        w_ = %s + %s;\n", x, y);
        else if (u && a == 12) out(e, "        w_ = %s * %s;\n", x, y);
        else if (u && a == 8) out(e, "        w_ = %s + %s * %s;\n", z, x, y);
        else out(e, "        w_ = neon_long3(c, %u, %u, %d, %s, %s, %s);\n", a, u, esz, x, y, z);
        ne_put(e, hi ? "o1_" : "o0_", wide, idx);
    }
    out(e, "        }\n");
    ne_close(e, 2, d);
    return true;
}

static bool ne_two_reg_misc(emitter *e, uint32_t i)
{
    uint32_t a = (i >> 16) & 3, b = (i >> 6) & 0x1F, sz = (i >> 18) & 3, q = (i >> 6) & 1;
    uint32_t d = ne_d(i), m = ne_m(i);
    int esz = 8 << sz, lanes = 64 / esz, regs = q ? 2 : 1;
    char x[64], y[64], v[8], mv[8], dv[8];
    if ((a == 0 && (b >> 2) == 3) || (a == 1 && b == 11) || (a == 2 && (b == 14 || b == 15))) {
        /* AESE AESD AESMC AESIMC, SHA1H SHA1SU1 SHA256SU0 */
        if (sz != (a ? 2u : 0u) || ((d | m) & 1)) return undef(e);
        if (a == 0) out(e, "        neon_aes(%uu, &c->vfp.d[%u], &c->vfp.d[%u]);\n", b & 3, d, m);
        else out(e, "        neon_sha2(%uu, &c->vfp.d[%u], &c->vfp.d[%u]);\n", a == 1 ? 0 : b - 13, d, m);
        return true;
    }
    if (q && ((d | m) & 1) && !(a == 2 && b >= 8)) return undef(e);

    if (a == 2) {
        uint32_t op = b >> 1;
        if (op == 0) {   /* VSWP */
            ne_open(e, regs, -1, (int)m, (int)d);
            for (int r = 0; r < regs; r++) out(e, "        c->vfp.d[%u] = m%d_; c->vfp.d[%u] = d%d_;\n", d + (uint32_t)r, r, m + (uint32_t)r, r);
            out(e, "        (void)o0_; (void)o1_; (void)w_; }\n");
            return true;
        }
        if (op >= 1 && op <= 3) {   /* VTRN VUZP VZIP: the elements' new places worked out here */
            int total = lanes * regs, rx[16], ry[16];   /* element numbers: 0.. the d side, 16.. the m side */
            if (sz == 3) return undef(e);
            for (int k = 0; k < total; k += (op == 1 ? 2 : 1)) {
                if (op == 1) { rx[k] = k; rx[k + 1] = 16 + k; ry[k] = k + 1; ry[k + 1] = 16 + k + 1; }
                else if (op == 2) { if (k < total / 2) { rx[k] = 2 * k; rx[k + total / 2] = 16 + 2 * k; ry[k] = 2 * k + 1; ry[k + total / 2] = 16 + 2 * k + 1; } }
                else if (k < total / 2) { rx[2 * k] = k; rx[2 * k + 1] = 16 + k; ry[2 * k] = k + total / 2; ry[2 * k + 1] = 16 + k + total / 2; }
            }
            ne_open(e, regs, -1, (int)m, (int)d);
            out(e, "        { uint64_t p0_ = 0, p1_ = 0;\n");
            for (int k = 0; k < total; k++) {
                for (int side = 0; side < 2; side++) {
                    int el = side ? ry[k] : rx[k], idx = el & 15;
                    char srcv[8], dst[8];
                    snprintf(srcv, sizeof srcv, "%c%d_", el >= 16 ? 'm' : 'd', idx / lanes);
                    snprintf(dst, sizeof dst, "%c%d_", side ? 'p' : 'o', k / lanes);
                    ne_lane(x, sizeof x, srcv, esz, idx % lanes);
                    out(e, "        w_ = %s;\n", x);
                    ne_put(e, dst, esz, k % lanes);
                }
            }
            for (int r = 0; r < regs; r++) out(e, "        c->vfp.d[%u] = o%d_; c->vfp.d[%u] = p%d_;\n", d + (uint32_t)r, r, m + (uint32_t)r, r);
            out(e, "        } (void)w_; }\n");
            return true;
        }
        if (op == 4 || op == 5) {   /* VMOVN VQMOVUN VQMOVN: Q -> D */
            if (m & 1 || sz == 3) return undef(e);
            ne_open(e, 2, -1, (int)m, -1);
            for (int k = 0; k < lanes; k++) {
                ne_lane(x, sizeof x, k / (lanes / 2) ? "m1_" : "m0_", esz * 2, k % (lanes / 2));
                if (b == 8) out(e, "        w_ = %s;\n", x);
                else out(e, "        w_ = neon_movn(c, %u, %d, %s);\n", b, esz, x);
                ne_put(e, "o0_", esz, k);
            }
            ne_close(e, 1, d);
            return true;
        }
        if (b == 12) {   /* VSHLL (shift = esize) */
            if (d & 1 || sz == 3) return undef(e);
            ne_open(e, 1, -1, (int)m, -1);
            for (int k = 0; k < lanes; k++) {
                ne_lane(x, sizeof x, "m0_", esz, k);
                out(e, "        w_ = %s << %d;\n", x, esz);
                ne_put(e, k / (lanes / 2) ? "o1_" : "o0_", esz * 2, k % (lanes / 2));
            }
            ne_close(e, 2, d);
            return true;
        }
        return undef(e);
    }

    if (a == 0 && b >> 1 <= 2) {   /* VREV64 VREV32 VREV16 */
        int group = (b >> 1) == 0 ? 64 : (b >> 1) == 1 ? 32 : 16, per = group / esz;
        if (esz >= group) return undef(e);
        ne_open(e, regs, -1, (int)m, -1);
        for (int r = 0; r < regs; r++) {
            snprintf(mv, sizeof mv, "m%d_", r);
            snprintf(v, sizeof v, "o%d_", r);
            for (int k = 0; k < lanes; k++) {
                int base = k / per * per;
                ne_lane(x, sizeof x, mv, esz, k);
                out(e, "        w_ = %s;\n", x);
                ne_put(e, v, esz, base + (per - 1 - (k - base)));
            }
        }
        ne_close(e, regs, d);
        return true;
    }
    if (a == 0 && ((b >> 2) == 2 || (b >> 2) == 6)) {   /* VPADDL / VPADAL */
        bool uns = (b >> 1) & 1, acc = (b >> 2) == 6;
        if (sz == 3) return undef(e);
        ne_open(e, regs, -1, (int)m, acc ? (int)d : -1);
        for (int r = 0; r < regs; r++) {
            snprintf(mv, sizeof mv, "m%d_", r);
            snprintf(dv, sizeof dv, "d%d_", r);
            snprintf(v, sizeof v, "o%d_", r);
            for (int k = 0; k < lanes / 2; k++) {
                ne_lane(x, sizeof x, mv, esz, 2 * k);
                ne_lane(y, sizeof y, mv, esz, 2 * k + 1);
                out(e, "        w_ = neon_paddl(%d, %d, %s, %s);\n", uns, esz, x, y);
                if (acc) { ne_lane(x, sizeof x, dv, esz * 2, k); out(e, "        w_ += %s;\n", x); }
                ne_put(e, v, esz * 2, k);
            }
        }
        ne_close(e, regs, d);
        return true;
    }
    if (!neon_misc_ok(a << 5 | b >> 1, esz)) return undef(e);
    ne_open(e, regs, -1, (int)m, -1);
    for (int r = 0; r < regs; r++) {
        uint32_t key = a << 5 | b >> 1;
        snprintf(mv, sizeof mv, "m%d_", r);
        snprintf(v, sizeof v, "o%d_", r);
        for (int k = 0; k < lanes; k++) {
            ne_lane(x, sizeof x, mv, esz, k);
            if (key == 0x0B) out(e, "        w_ = ~%s;\n", x);
            else if (key == 0x2E) out(e, "        w_ = %s & 0x7FFFFFFF;\n", x);
            else if (key == 0x2F) out(e, "        w_ = %s ^ 0x80000000u;\n", x);
            else out(e, "        w_ = neon_misc(c, 0x%X, %d, %s);\n", key, esz, x);
            ne_put(e, v, esz, k);
        }
    }
    ne_close(e, regs, d);
    return true;
}

/* NEON data processing (0xF2 / 0xF3), in a32_exec_neon's order */
static bool emit_neon_dp(emitter *e, uint32_t i)
{
    if ((i & 0xFFB00010) == 0xF2B00000) {   /* VEXT: bytes imm4 on of n:m */
        uint32_t q = (i >> 6) & 1, imm4 = (i >> 8) & 15, d = ne_d(i), n = ne_n(i), m = ne_m(i);
        int regs = q ? 2 : 1;
        if ((!q && imm4 > 7) || (q && ((d | n | m) & 1))) return undef(e);
        out(e, "    { uint64_t w_[4] = {c->vfp.d[%u], c->vfp.d[%u], c->vfp.d[%u], c->vfp.d[%u]};\n",
            n, q ? n + 1 : m, m, q ? m + 1 : m);   /* the source, word by word (D: n, m) */
        for (int r = 0; r < regs; r++) {
            uint32_t at = imm4 + 8 * (uint32_t)r, wd = at / 8, sh = (at % 8) * 8;
            if (sh) out(e, "        c->vfp.d[%u] = w_[%u] >> %u | w_[%u] << %u;\n", d + (uint32_t)r, wd, sh, wd + 1, 64 - sh);
            else out(e, "        c->vfp.d[%u] = w_[%u];\n", d + (uint32_t)r, wd);
        }
        out(e, "    }\n");
        return true;
    }
    if ((i & 0xFFB00C10) == 0xF3B00800) {   /* VTBL / VTBX */
        uint32_t len = ((i >> 8) & 3) + 1, x = (i >> 6) & 1, d = ne_d(i), n = ne_n(i), m = ne_m(i);
        if (n + len > 32) return undef(e);
        out(e, "    { uint64_t t_[4], i_ = c->vfp.d[%u], o_ = c->vfp.d[%u], w_;\n", m, d);
        for (uint32_t k = 0; k < len; k++) out(e, "        t_[%u] = c->vfp.d[%u];\n", k, n + k);
        for (int k = 0; k < 8; k++) {
            out(e, "        w_ = i_ >> %d & 0xFF; if (w_ < %u) o_ = (o_ & ~0x%llXull) | (t_[w_ >> 3] >> (w_ & 7) * 8 & 0xFF) << %d;\n",
                8 * k, len * 8, 0xFFull << (8 * k), 8 * k);
            if (!x) out(e, "        else o_ &= ~0x%llXull;\n", 0xFFull << (8 * k));
        }
        out(e, "        c->vfp.d[%u] = o_; }\n", d);
        return true;
    }
    if ((i & 0xFFB00F90) == 0xF3B00C00) {   /* VDUP (scalar) */
        uint32_t imm4 = (i >> 16) & 15, q = (i >> 6) & 1, d = ne_d(i), m = ne_m(i);
        int esz, idx;
        char x[64], src[16];
        if (imm4 & 1) { esz = 8; idx = (int)(imm4 >> 1); }
        else if (imm4 & 2) { esz = 16; idx = (int)(imm4 >> 2); }
        else if (imm4 & 4) { esz = 32; idx = (int)(imm4 >> 3); }
        else return undef(e);
        if (q && (d & 1)) return undef(e);
        snprintf(src, sizeof src, "c->vfp.d[%u]", m);
        ne_lane(x, sizeof x, src, esz, idx);
        out(e, "    { uint64_t w_ = %s * 0x%llXull;\n        c->vfp.d[%u] = w_;\n", x,
            esz == 8 ? 0x0101010101010101ull : esz == 16 ? 0x0001000100010001ull : 0x0000000100000001ull, d);
        if (q) out(e, "        c->vfp.d[%u] = w_;\n", d + 1);
        out(e, "    }\n");
        return true;
    }
    if ((i & 0xFFB00810) == 0xF3B00000) return ne_two_reg_misc(e, i);
    if (!(i & (1u << 23))) return ne_three_same(e, i);
    if ((i & 0x00B80090) == 0x00800010) return emit_neon_imm(e, i);
    if (i & 0x10) return ne_two_reg_shift(e, i);
    if (((i >> 20) & 3) != 3) return ne_long_or_scalar(e, i);
    return undef(e);
}

/* one element of ebytes at base_ + off: checked, then into (or from) lane idx of register reg */
static void ne_elem(emitter *e, uint32_t a, uint32_t i, bool l, uint32_t off, int ebytes, uint32_t reg, int idx)
{
    static const char *const ty[9] = {0, "uint8_t", "uint16_t", 0, "uint32_t", 0, 0, 0, "uint64_t"};
    int esz = ebytes * 8;
    out(e, "        ad_ = base_ + %uu;\n        if (!OKN(ad_, %d, %d)) {\n", off, ebytes, l ? 1 : 2);
    fault(e, a, i, "            ");
    out(e, "        }\n");
    if (l && esz == 64) out(e, "        c->vfp.d[%u] = *(uint64_t *)(M + ad_);\n", reg);
    else if (l) out(e, "        c->vfp.d[%u] = (c->vfp.d[%u] & ~0x%llXull) | (uint64_t)*(%s *)(M + ad_) << %d;\n", reg, reg,
                    (unsigned long long)(NE_MASK(esz) << (idx * esz)), ty[ebytes], idx * esz);
    else out(e, "        *(%s *)(M + ad_) = (%s)(c->vfp.d[%u] >> %d);\n", ty[ebytes], ty[ebytes], reg, idx * esz);
}

/* element and structure loads and stores (0xF4), as a32_neon.c's load_store: element by element
   (a fault leaves the earlier ones done), then the writeback */
static bool emit_neon_ls(emitter *e, uint32_t a, uint32_t i)
{
    bool all = (i >> 23) & 1, l = (i >> 21) & 1;
    uint32_t rn = (i >> 16) & 15, rm = i & 15, type = (i >> 8) & 15, d = ne_d(i), bytes = 0;
    char rb[32];
    reg(rb, sizeof rb, rn, a);   /* (the pc as the base: its value here; the writeback goes nowhere) */
    if (!all) {
        static const int inter_t[11] = {4, 4, 1, 2, 3, 3, 1, 1, 2, 2, 1};
        static const int vld1_regs[11] = {0, 0, 4, 0, 0, 0, 3, 1, 0, 0, 2};
        int esz = 8 << ((i >> 6) & 3), lanes = 64 / esz, ebytes = esz / 8;
        if (type > 10) return undef(e);
        if (inter_t[type] == 1) {
            if (d + (uint32_t)vld1_regs[type] > 32) return undef(e);
            out(e, "        base_ = %s;\n", rb);
            for (int r = 0; r < vld1_regs[type]; r++, bytes += 8) ne_elem(e, a, i, l, bytes, 8, d + (uint32_t)r, 0);
        } else {
            int inter = inter_t[type], groups = type == 3 ? 2 : 1;
            int inc = (type == 1 || type == 3 || type == 5 || type == 9) ? 2 : 1;
            if (esz == 64 || d + (uint32_t)(groups - 1 + (inter - 1) * inc) > 31) return undef(e);
            out(e, "        base_ = %s;\n", rb);
            for (int g = 0; g < groups; g++)
                for (int k = 0; k < lanes; k++)
                    for (int el = 0; el < inter; el++, bytes += (uint32_t)ebytes)
                        ne_elem(e, a, i, l, bytes, ebytes, d + (uint32_t)(g + el * inc), k);
        }
    } else if ((type & 0xC) == 0xC) {   /* all lanes: VLDn {Dd[]} */
        int n = (int)(type & 3) + 1, sz = (int)((i >> 6) & 3), esz = 8 << sz, tbit = (i >> 5) & 1;
        int each = n == 1 ? (tbit ? 2 : 1) : 1, inc = n == 1 ? 1 : (tbit ? 2 : 1);
        static const char *const ty[5] = {0, "uint8_t", "uint16_t", 0, "uint32_t"};
        if (!l || sz == 3 || d + (uint32_t)((n - 1) * inc + each - 1) > 31) return undef(e);
        out(e, "        base_ = %s;\n", rb);
        for (int el = 0; el < n; el++, bytes += (uint32_t)(esz / 8)) {
            out(e, "        ad_ = base_ + %uu;\n        if (!OKN(ad_, %d, 1)) {\n", bytes, esz / 8);
            fault(e, a, i, "            ");
            out(e, "        }\n        r64_ = (uint64_t)*(%s *)(M + ad_) * 0x%llXull;\n", ty[esz / 8],
                esz == 8 ? 0x0101010101010101ull : esz == 16 ? 0x0001000100010001ull : 0x0000000100000001ull);
            for (int r = 0; r < each; r++) out(e, "        c->vfp.d[%u] = r64_;\n", d + (uint32_t)(el * inc + r));
        }
    } else {   /* single lane: VLDn / VSTn {Dd[x]} */
        int n = (int)(type & 3) + 1, sz = (int)(type >> 2), esz = 8 << sz;
        uint32_t ia = (i >> 4) & 15;
        int idx = (int)(ia >> (sz + 1)), inc = 1;
        if (sz == 1 && (ia & 2)) inc = 2;
        if (sz == 2 && (ia & 4)) inc = 2;
        if (d + (uint32_t)((n - 1) * inc) > 31) return undef(e);
        out(e, "        base_ = %s;\n", rb);
        for (int el = 0; el < n; el++, bytes += (uint32_t)(esz / 8)) ne_elem(e, a, i, l, bytes, esz / 8, d + (uint32_t)(el * inc), idx);
    }
    if (rm == 13) out(e, "        c->r[%u] = base_ + %uu;\n", rn, bytes);
    else if (rm != 15) out(e, "        c->r[%u] = base_ + c->r[%u];\n", rn, rm);
    return true;
}

/* exec_misc: the halfword multiplies, MRS / MSR (APSR), BX BXJ BLX (odd encodings), CLZ, QADD
   QSUB QDADD QDSUB, BKPT. Registers are always assigned with "c->r[n] = " (the localiser looks for that). */
static bool emit_misc(emitter *e, uint32_t i)
{
    uint32_t a = e->ca, op = (i >> 21) & 3, op2 = (i >> 4) & 7, rd = (i >> 12) & 15;
    char rm[32], rn[32];
    reg(rm, sizeof rm, i & 15, a);
    reg(rn, sizeof rn, (i >> 16) & 15, a);
    if (i & 0x80) {   /* Rd 19..16, Ra 15..12, Rm 11..8, Rn 3..0 */
        uint32_t d = (i >> 16) & 15, ra = (i >> 12) & 15;
        bool x = (i >> 5) & 1, y = (i >> 6) & 1;
        char vm[32], vra[32], vd[32], hn[64], hm[64];
        reg(vm, sizeof vm, (i >> 8) & 15, a);
        reg(vra, sizeof vra, ra, a);
        reg(vd, sizeof vd, d, a);
        snprintf(hn, sizeof hn, "(int32_t)(int16_t)(%s%s)", rm, x ? " >> 16" : "");
        snprintf(hm, sizeof hm, "(int32_t)(int16_t)(%s%s)", vm, y ? " >> 16" : "");
        switch (op) {
        case 0:   /* SMLAxy: Q on overflow */
            out(e, "        r64_ = (uint64_t)((int64_t)%s * %s + (int32_t)%s);\n"
                   "        if ((int64_t)r64_ != (int32_t)r64_) c->q = 1;\n        c->r[%u] = (uint32_t)r64_;\n", hn, hm, vra, d);
            return true;
        case 1:   /* SMLAWy (x clear) / SMULWy */
            out(e, "        r64_ = (uint64_t)(((int64_t)(int32_t)%s * %s) >> 16);\n", rm, hm);
            if (!x)
                out(e, "        r64_ = (uint64_t)((int64_t)r64_ + (int32_t)%s);\n"
                       "        if ((int64_t)r64_ != (int32_t)r64_) c->q = 1;\n", vra);
            out(e, "        c->r[%u] = (uint32_t)r64_;\n", d);
            return true;
        case 2:   /* SMLALxy: RdHi 19..16, RdLo 15..12 */
            out(e, "        r64_ = ((uint64_t)%s << 32 | %s) + (uint64_t)((int64_t)%s * %s);\n"
                   "        c->r[%u] = (uint32_t)r64_;\n        c->r[%u] = (uint32_t)(r64_ >> 32);\n", vd, vra, hn, hm, ra, d);
            return true;
        default:  /* SMULxy */
            out(e, "        c->r[%u] = (uint32_t)(%s * %s);\n", d, hn, hm);
            return true;
        }
    }
    switch (op2) {
    case 0:
        if (op & 1) {   /* MSR (register), the APSR */
            emit_msr(e, (i >> 18) & 3 ? (i >> 16) & 15 : 0, rm);
            return true;
        }
        out(e, "        c->r[%u] = (uint32_t)c->n << 31 | (uint32_t)c->z << 30 | (uint32_t)c->c << 29 | (uint32_t)c->v << 28 |"
               " (uint32_t)c->q << 27 | (uint32_t)(c->ge & 15) << 16 | (uint32_t)c->thumb << 5 | 0x10u;\n", rd);   /* MRS */
        return true;
    case 1:
        if (op == 1) { out(e, "        v_ = %s;\n", rm); leave_bx(e, "v_"); return true; }   /* BX */
        if (op == 3) { out(e, "        c->r[%u] = pen_clz(%s);\n", rd, rm); return true; }   /* CLZ */
        return undef(e);
    case 2:
        if (op == 1) { out(e, "        v_ = %s;\n", rm); leave_bx(e, "v_"); return true; }   /* BXJ: as BX */
        return undef(e);
    case 3:
        if (op == 1) {   /* BLX (register) */
            out(e, "        v_ = %s; c->r[14] = 0x%08Xu;\n", rm, a + 4);
            leave_bx(e, "v_");
            return true;
        }
        return undef(e);
    case 5:   /* QADD QSUB QDADD QDSUB */
        out(e, "        c->r[%u] = a32o_qadd(c, %s, %s, %uu);\n", rd, rn, rm, op);
        return true;
    case 7:
        if (op == 1) {   /* BKPT */
            out(e, "        c->svc_imm = 0x%04Xu;\n", (i >> 4 & 0xFFF0) | (i & 15));
            return stop_at(e, "A32_BKPT");
        }
        return undef(e);
    default:
        return undef(e);
    }
}

/* Media instructions, as the interpreter's exec_media */
static bool emit_media(emitter *e, uint32_t a, uint32_t i)
{
    uint32_t op1 = (i >> 20) & 0x1F, op2 = (i >> 5) & 7;
    uint32_t rn = (i >> 16) & 15, rd = (i >> 12) & 15, rs = (i >> 8) & 15, rm = i & 15, rot = (i >> 10) & 3;
    char vn[32], vd[32], vs[32], vm[32];
    reg(vn, sizeof vn, rn, a);
    reg(vd, sizeof vd, rd, a);
    reg(vs, sizeof vs, rs, a);
    reg(vm, sizeof vm, rm, a);
    if ((op1 & 0x18) == 0) {   /* parallel add and subtract */
        uint32_t prefix = (i >> 20) & 7;
        if (!a32o_parallel_ok(prefix, op2)) return undef(e);
        out(e, "        c->r[%u] = a32o_parallel(c, %uu, %uu, %s, %s);\n", rd, prefix, op2, vn, vm);
        return true;
    }
    if ((op1 & 0x18) == 0x08) {
        int ext = -1;
        uint32_t sh = (i >> 7) & 31;
        if (op1 == 0x08 && !(op2 & 1)) {   /* PKHBT / PKHTB (ASR #0 means 32) */
            if (op2 & 2) out(e, "        c->r[%u] = (%s & 0xFFFF0000u) | ((uint32_t)((int32_t)%s >> %u) & 0xFFFFu);\n", rd, vn, vm, sh ? sh : 31);
            else out(e, "        c->r[%u] = (%s & 0xFFFFu) | ((%s << %u) & 0xFFFF0000u);\n", rd, vn, vm, sh);
            return true;
        }
        if (op1 == 0x08 && op2 == 3) ext = 4;
        else if (op1 == 0x08 && op2 == 5) {   /* SEL */
            out(e, "        c->r[%u] = a32o_sel(c->ge, %s, %s);\n", rd, vn, vm);
            return true;
        } else if ((op1 & 0x1A) == 0x0A && !(op2 & 1)) {   /* SSAT / USAT */
            char v[64];
            if (i & 0x40) snprintf(v, sizeof v, "(int32_t)%s >> %u", vm, sh ? sh : 31);
            else snprintf(v, sizeof v, "(int32_t)(%s << %u)", vm, sh);
            out(e, "        c->r[%u] = a32o_ssat(c, %s, %uu, %d);\n", rd, v, (i >> 16) & 31, (op1 & 4) != 0);
            return true;
        } else if ((op1 == 0x0A || op1 == 0x0E) && op2 == 1) {   /* SSAT16 / USAT16 */
            out(e, "        c->r[%u] = a32o_ssat16(c, %s, %uu, %d);\n", rd, vm, (i >> 16) & 15, op1 == 0x0E);
            return true;
        } else if (op1 == 0x0A && op2 == 3) ext = 0;
        else if (op1 == 0x0B && op2 == 3) ext = 1;
        else if (op1 == 0x0C && op2 == 3) ext = 5;
        else if (op1 == 0x0E && op2 == 3) ext = 2;
        else if (op1 == 0x0F && op2 == 3) ext = 3;
        else if ((op1 == 0x0B || op1 == 0x0F) && (op2 == 1 || op2 == 5)) {
            out(e, "        v_ = %s;\n", vm);
            if (op1 == 0x0F && op2 == 1)   /* RBIT */
                out(e, "        c->r[%u] = pen_rbit(v_);\n", rd);
            else if (op1 == 0x0B && op2 == 1)   /* REV */
                out(e, "        c->r[%u] = v_ >> 24 | (v_ >> 8 & 0xFF00u) | (v_ << 8 & 0xFF0000u) | v_ << 24;\n", rd);
            else if (op1 == 0x0B)          /* REV16 */
                out(e, "        c->r[%u] = (v_ >> 8 & 0x00FF00FFu) | (v_ << 8 & 0xFF00FF00u);\n", rd);
            else                           /* REVSH */
                out(e, "        c->r[%u] = (uint32_t)(int32_t)(int16_t)((v_ >> 8 & 0xFFu) | (v_ << 8 & 0xFF00u));\n", rd);
            return true;
        }
        if (ext < 0) return undef(e);
        {   /* SXTB SXTH UXTB UXTH SXTB16 UXTB16, and with an add unless Rn is 15 */
            static const char *const kinds[6] = {"(uint32_t)(int32_t)(int8_t)m_", "(uint32_t)(int32_t)(int16_t)m_", "(m_ & 0xFFu)",
                                                 "(m_ & 0xFFFFu)", "a32o_sxtb16(m_)", "(m_ & 0x00FF00FFu)"};
            if (rot) out(e, "        m_ = %s; m_ = (m_ >> %u) | (m_ << %u);\n", vm, rot * 8, 32 - rot * 8);
            else out(e, "        m_ = %s;\n", vm);
            if (rn == 15) out(e, "        c->r[%u] = %s;\n", rd, kinds[ext]);
            else if (ext >= 4) out(e, "        c->r[%u] = a32o_add16x2(%s, %s);\n", rd, vn, kinds[ext]);
            else out(e, "        c->r[%u] = %s + %s;\n", rd, vn, kinds[ext]);
        }
        return true;
    }
    if ((op1 & 0x18) == 0x10) {   /* Rd 19..16, Ra 15..12, Rm 11..8, Rn 3..0 */
        uint32_t d = rn, ra = rd;
        const char *n = vm, *m = vs, *va = vd, *vdd = vn;
        if ((op1 == 0x11 || op1 == 0x13) && op2 == 0) {
            out(e, "        x_ = %s; y_ = %s;\n", n, m);
            if (op1 == 0x11)   /* SDIV: by 0 gives 0, INT_MIN / -1 gives INT_MIN */
                out(e, "        c->r[%u] = y_ == 0 ? 0u : (x_ == 0x80000000u && y_ == 0xFFFFFFFFu) ? x_"
                       " : (uint32_t)((int32_t)x_ / (int32_t)y_);\n", d);
            else               /* UDIV */
                out(e, "        c->r[%u] = y_ == 0 ? 0u : x_ / y_;\n", d);
            return true;
        }
        if (op1 == 0x10 || op1 == 0x14) {   /* SMLAD SMLSD SMUAD SMUSD SMLALD SMLSLD */
            if (op2 & 4) return undef(e);
            out(e, "        r64_ = (uint64_t)a32o_dual(%s, %s, %uu);\n", n, m, op2);
            if (op1 == 0x14) {
                out(e, "        r64_ += (uint64_t)%s << 32 | %s;\n        c->r[%u] = (uint32_t)r64_;\n        c->r[%u] = (uint32_t)(r64_ >> 32);\n",
                    vdd, va, ra, d);
                return true;
            }
            if (ra != 15) out(e, "        r64_ += (uint64_t)(int64_t)(int32_t)%s;\n", va);
            out(e, "        if ((int64_t)r64_ != (int32_t)r64_) c->q = 1;\n        c->r[%u] = (uint32_t)r64_;\n", d);
            return true;
        }
        if (op1 == 0x15) {   /* SMMLA SMMUL SMMLS (R: round) */
            if ((op2 & 6) != 0 && (op2 & 6) != 6) return undef(e);
            out(e, "        r64_ = (uint64_t)((int64_t)(int32_t)%s * (int32_t)%s);\n", n, m);
            if ((op2 & 6) == 6) out(e, "        r64_ = ((uint64_t)%s << 32) - r64_;\n", va);
            else if (ra != 15) out(e, "        r64_ += (uint64_t)%s << 32;\n", va);
            out(e, "        c->r[%u] = (uint32_t)((r64_%s) >> 32);\n", d, (op2 & 1) ? " + 0x80000000u" : "");
            return true;
        }
        return undef(e);
    }
    if (op1 == 0x18 && op2 == 0) {   /* USAD8 / USADA8 */
        if (rd != 15) out(e, "        c->r[%u] = a32o_usad8(%s, %s) + %s;\n", rn, vm, vs, vd);
        else out(e, "        c->r[%u] = a32o_usad8(%s, %s);\n", rn, vm, vs);
        return true;
    }
    {
        uint32_t lsb = (i >> 7) & 31, w = (i >> 16) & 31;
        if ((op1 & 0x1E) == 0x1A && (op2 & 3) == 2) {   /* SBFX */
            if (lsb + w > 31) return undef(e);
            out(e, "        c->r[%u] = (uint32_t)((int32_t)(%s << %u) >> %u);\n", rd, vm, 31 - (lsb + w), 31 - w);
            return true;
        }
        if ((op1 & 0x1E) == 0x1E && (op2 & 3) == 2) {   /* UBFX */
            if (lsb + w > 31) return undef(e);
            out(e, "        c->r[%u] = (%s >> %u) & 0x%08Xu;\n", rd, vm, lsb, (uint32_t)(((uint64_t)1 << (w + 1)) - 1));
            return true;
        }
        if ((op1 & 0x1E) == 0x1C && (op2 & 3) == 0) {   /* BFC (Rm 15) / BFI; w is the msb here */
            uint32_t mask;
            if (w < lsb) return undef(e);
            mask = (uint32_t)((((uint64_t)1 << (w - lsb + 1)) - 1) << lsb);
            if (rm == 15) out(e, "        c->r[%u] = %s & 0x%08Xu;\n", rd, vd, ~mask);
            else out(e, "        c->r[%u] = (%s & 0x%08Xu) | ((%s << %u) & 0x%08Xu);\n", rd, vd, ~mask, vm, lsb, mask);
            return true;
        }
    }
    return undef(e);
}

/* One instruction. Returns false when it doesn't fall through to the next one. */
static bool emit_insn(emitter *e, uint32_t a, uint32_t i)
{
    uint32_t cond = COND(i);
    bool conditional = cond != 0xE;
    const char *ind = conditional ? "        " : "    ";
    size_t mark = e->len;   /* where to go back to if the interpreter does this one after all */
    bool native = false;
    bool control = is_b(i) || (cond != 0xF && (is_bx(i) || is_blx_reg(i))) || writes_pc(i) || is_svc(i);
    uint32_t pending_before;

    e->ca = a;
    e->ci = i;

    e->pending++;   /* this one counts (a failed condition included) */
    pending_before = e->pending;
    if (cond != 0xF && control) {   /* it can leave: count everything so far first */
        flush_steps(e, (int)e->pending, "    ");
        e->pending = 0;
    }
    if (cond != 0xF) {
        if (conditional) out(e, "    if (%s) {\n", cond_c[cond]);
        else out(e, "    {\n");
    }
    if (is_b(i)) {   /* B / BL */
        uint32_t t = branch_target(a, i);
        if (i & (1u << 24)) {
            out(e, "%sc->r[14] = 0x%08Xu; c->pc = 0x%08Xu;\n", ind, a + 4, t);
            if (in_text(e->an, t) && (e->an->flags[idx(e->an, t)] & F_ENTRY))
                /* a direct C call; if the callee left elsewhere (a tail call to another function, say),
                   carry on nested until the code comes back here */
                out(e, "%s{ s_ = f_%08X(c); if (s_ != A32_OK) return s_; }\n"
                       "%sif (c->pc != 0x%08Xu || c->thumb) { s_ = pen_RT->call(c, 0x%08Xu); if (s_ != A32_OK) return s_;"
                       " if (c->pc != 0x%08Xu || c->thumb) return A32_OK; }\n", ind, t, ind, a + 4, a + 4, a + 4);
            else   /* another module, or code the analysis didn't make a function of: a nested call */
                out(e, "%ss_ = pen_RT->call(c, 0x%08Xu); if (s_ != A32_OK) return s_;\n"
                       "%sif (c->pc != 0x%08Xu || c->thumb) return A32_OK;\n", ind, a + 4, ind, a + 4);
        } else {
            jump(e, a, t, ind);
        }
        out(e, "    }\n");
        e->st->native++;
        return conditional || (i & (1u << 24));
    }
    if (cond != 0xF && (is_bx(i) || is_blx_reg(i))) {
        char rm[32];
        reg(rm, sizeof rm, i & 15, a);
        out(e, "%sv_ = %s;\n", ind, rm);
        if (is_blx_reg(i)) {   /* a call through a register: nested, then on natively */
            out(e, "%sc->r[14] = 0x%08Xu; BXW(v_);\n", ind, a + 4);
            out(e, "%ss_ = pen_RT->call(c, 0x%08Xu); if (s_ != A32_OK) return s_;\n"
                   "%sif (c->pc != 0x%08Xu || c->thumb) return A32_OK;\n    }\n", ind, a + 4, ind, a + 4);
            e->st->native++;
            return true;
        }
        out(e, "%sBXW(v_); return A32_OK;\n    }\n", ind);
        e->st->native++;
        return conditional;
    }
    if (is_svc(i)) {   /* a kernel call: stop here as the interpreter does (counted, pc after it) */
        out(e, "%sc->svc_imm = 0x%06Xu; c->pc = 0x%08Xu; c->r[15] = 0x%08Xu; c->stop_insn = 0x%08Xu; return A32_SVC;\n    }\n",
            ind, i & 0xFFFFFF, a + 4, a + 4, i);
        e->st->native++;
        return conditional;
    }
    if (cond == 0xF && (i & 0x0E000000) == 0x0A000000) {   /* BLX immediate: to Thumb */
        flush_steps(e, (int)e->pending, "    ");
        e->pending = 0;
        out(e, "    c->r[14] = 0x%08Xu; c->pc = 0x%08Xu; c->thumb = 1; return A32_OK;\n", a + 4,
            a + 8 + (uint32_t)(((int32_t)(i << 8)) >> 6) + ((i >> 23) & 2));
        e->st->native++;
        return false;
    }
    if (cond == 0xF && (i & 0xFFFFFF00) == 0xF57FF000) {
        uint32_t op = (i >> 4) & 15;
        if (op == 1) out(e, "    c->excl_valid = 0;\n");   /* CLREX */
        else if (op >= 4 && op <= 6) out(e, "    pen_RT->fence();\n");   /* DSB DMB ISB */
        else undef(e);
        e->st->native++;
        return true;
    }
    if (cond == 0xF && ((i & 0xFF30F000) == 0xF510F000 || (i & 0xFF30F010) == 0xF710F000 ||
                        (i & 0xFF70F000) == 0xF450F000 || (i & 0xFF70F010) == 0xF650F000)) {
        out(e, "    /* PLD PLDW PLI */\n");
        e->st->native++;
        return true;
    }
    if (cond == 0xF) {   /* the interpreter's exec_uncond order: ARMv8 VFP, then NEON */
        if ((i & 0xFF000E10) == 0xFE000A00) native = emit_vfp_v8(e, i);
        else if ((i & 0xFE000000) == 0xF2000000) native = emit_neon_dp(e, i);
        else if ((i & 0xFF100000) == 0xF4000000) native = emit_neon_ls(e, a, i);
        else native = undef(e);
        if (native) {
            e->st->native++;
            return true;
        }
        e->len = mark;
        e->pending = pending_before;
    }
    if (cond != 0xF) {
        switch (CLASS(i)) {
        case 0:
            if ((i & 0x90) == 0x90) {
                if ((i & 0x60) == 0) {
                    native = (i & (1u << 24)) ? emit_sync(e, a, i) : emit_mul(e, i);   /* LDREX ... / MUL MLA UMULL ... */
                } else {
                    uint32_t op2 = (i >> 5) & 3;
                    if (op2 == 1 || ((i >> 20) & 1)) native = emit_extra_ls(e, a, i);   /* LDRH STRH LDRSB LDRSH */
                    else native = emit_ldrd_strd(e, a, i);                              /* LDRD STRD */
                }
            } else if ((i & 0x01900000) != 0x01000000) {
                native = emit_dp(e, a, i, false);
            } else {
                native = emit_misc(e, i);   /* CLZ, halfword multiplies */
            }
            break;
        case 1:
            if ((i & 0x01900000) == 0x01000000) {
                uint32_t op = (i >> 20) & 0x1F, rd = (i >> 12) & 15, imm16 = ((i >> 4) & 0xF000) | (i & 0xFFF);
                char v[32];
                reg(v, sizeof v, rd, a);
                native = true;
                if (op == 0x10) out(e, "        c->r[%u] = 0x%04Xu;\n", rd, imm16);   /* MOVW */
                else if (op == 0x14) out(e, "        c->r[%u] = (%s & 0xFFFFu) | 0x%04Xu << 16;\n", rd, v, imm16);   /* MOVT */
                else if ((i & 0x0FFFFF00) == 0x0320F000) out(e, "        /* hint */\n");   /* NOP YIELD WFE WFI SEV */
                else if (op == 0x12) {   /* MSR immediate */
                    uint32_t rot = (i >> 7) & 0x1E, v8 = i & 0xFF;
                    snprintf(v, sizeof v, "0x%08Xu", rot ? (v8 >> rot) | (v8 << (32 - rot)) : v8);
                    emit_msr(e, (i >> 16) & 15, v);
                } else {
                    undef(e);
                }
            } else {
                native = emit_dp(e, a, i, true);
            }
            break;
        case 2: native = emit_ls(e, a, i, false); break;
        case 3:
            if (!(i & 0x10)) native = emit_ls(e, a, i, true);
            else native = emit_media(e, a, i);
            break;
        case 4: native = emit_ldm(e, a, i); break;
        case 6: case 7: native = emit_vfp(e, a, i); break;
        default: break;
        }
        if (native) {
            out(e, "    }\n");
            e->st->native++;
            return !(writes_pc(i) && !conditional);
        }
        e->len = mark;   /* drop the partial output (and an early count): the interpreter does this one */
        e->pending = pending_before;
    }
    if (e->pending) {   /* the interpreter counts this one itself */
        flush_steps(e, (int)e->pending - 1, "    ");
        e->pending = 0;
    }
    out(e, "    FB(0x%08Xu, 0x%08Xu);\n", a, i);
    if (writes_pc(i) && !conditional) {
        out(e, "    return A32_OK;\n");   /* FB has returned already when the pc moved */
        return false;
    }
    return true;
}

static const char FILE_HEAD[] =
    "/* Generated by Penguin Explosion's recompiler from the user's own game: don't share it. */\n"
    "#define PEN_GENERATED 1\n"
    "#include \"pen_rt.h\"\n"
    "extern const pen_rt *pen_RT;\n"
    /* NEON's element operations, shared with the interpreter (its float functions through pen_rt) */
    "#define NEON_FMAF(x, y, z) pen_RT->fmaf(x, y, z)\n"
    "#define NEON_MINMAXF(x, y, min) pen_RT->minmaxf(x, y, min)\n"
    "#define NEON_SQRTF(x) ((float)pen_RT->sqrt((double)(x)))\n"
    "#include \"neon_ops.h\"\n"
    "#include \"a32_ops.h\"\n"
    "extern uint8_t *pen_M;\n"
    "extern const uint8_t *pen_P;\n"
    "#define M pen_M\n"
    /* an access inside one page (nearly all) checks one page; one that crosses a page checks both, and wrapping fails */
    "#define OKN(a, n, f) ((pen_P[(a) >> 12] & (f)) && (((a) & 0xFFFu) <= 0x1000u - (n) || \\\n"
    "    ((pen_P[((a) + (n) - 1) >> 12] & (f)) && (uint32_t)((a) + (n) - 1) >= (a))))\n"
    "#define BXW(v) do { uint32_t v__ = (v); if (v__ & 1) { c->thumb = 1; c->pc = v__ & ~1u; } else c->pc = v__ & ~3u; } while (0)\n"
    "/* the interpreter for one instruction, kept the way a32_run keeps it */\n"
    "#define FB(A, I) do { a32_stop s__; c->r[15] = (A) + 8; c->pc = (A) + 4; s__ = pen_RT->exec(c, (I)); \\\n"
    "    if (s__ != A32_OK) { c->stop_insn = (I); if (s__ == A32_SVC) c->steps++; else c->pc = (A); c->r[15] = c->pc; return s__; } \\\n"
    "    c->steps++; if (c->pc != (A) + 4 || c->thumb) return A32_OK; } while (0)\n"
    "/* the interpreter's shifter, by a register's bottom byte (0: no shift; 32 and more mean something) */\n"
    "static uint32_t pen_shr(uint32_t v, uint32_t t, uint32_t n, uint8_t cin, uint8_t *co)\n"
    "{\n"
    "    if (n == 0) { *co = cin; return v; }\n"
    "    switch (t) {\n"
    "    case 0: if (n < 32) { *co = (uint8_t)((v >> (32 - n)) & 1); return v << n; } *co = n == 32 ? (uint8_t)(v & 1) : 0; return 0;\n"
    "    case 1: if (n < 32) { *co = (uint8_t)((v >> (n - 1)) & 1); return v >> n; } *co = n == 32 ? (uint8_t)(v >> 31) : 0; return 0;\n"
    "    case 2: if (n < 32) { *co = (uint8_t)((v >> (n - 1)) & 1); return (uint32_t)((int32_t)v >> n); } *co = (uint8_t)(v >> 31); return (v >> 31) ? ~0u : 0;\n"
    "    default: n &= 31; if (n) v = (v >> n) | (v << (32 - n)); *co = (uint8_t)(v >> 31); return v;\n"
    "    }\n"
    "}\n"
    "/* CLZ */\n"
    "static uint32_t pen_clz(uint32_t v)\n"
    "{\n"
    "    uint32_t n = 0;\n"
    "    if (!v) return 32;\n"
    "    if (!(v >> 16)) { n += 16; v <<= 16; }\n"
    "    if (!(v >> 24)) { n += 8; v <<= 8; }\n"
    "    if (!(v >> 28)) { n += 4; v <<= 4; }\n"
    "    if (!(v >> 30)) { n += 2; v <<= 2; }\n"
    "    return n + (v >> 31 ? 0 : 1);\n"
    "}\n"
    "/* RBIT */\n"
    "static uint32_t pen_rbit(uint32_t v)\n"
    "{\n"
    "    v = (v >> 1 & 0x55555555u) | (v & 0x55555555u) << 1;\n"
    "    v = (v >> 2 & 0x33333333u) | (v & 0x33333333u) << 2;\n"
    "    v = (v >> 4 & 0x0F0F0F0Fu) | (v & 0x0F0F0F0Fu) << 4;\n"
    "    return v >> 24 | (v >> 8 & 0xFF00u) | (v << 8 & 0xFF0000u) | v << 24;\n"
    "}\n"
    "/* float to integer toward zero, the ARM way: NaN gives 0, out of range saturates */\n"
    "static uint32_t pen_f2s(double v)\n"
    "{\n"
    "    if (v != v) return 0;\n"
    "    if (v >= 2147483647.0) return 0x7FFFFFFFu;\n"
    "    if (v <= -2147483648.0) return 0x80000000u;\n"
    "    return (uint32_t)(int32_t)v;\n"
    "}\n"
    "static uint32_t pen_f2u(double v)\n"
    "{\n"
    "    if (v != v) return 0;\n"
    "    if (v >= 4294967295.0) return 0xFFFFFFFFu;\n"
    "    if (v <= 0) return 0;\n"
    "    return (uint32_t)v;\n"
    "}\n";


/* ---- guest registers as C locals ----
   TinyCC keeps nothing in host registers: every c->r[n] loads c from the stack and then the
   register. A function's body is written with c->r[n] and rewritten here so the registers it uses
   live in a local array R[] (one stack access each): loaded once at entry, written back (only the
   ones it assigns) before anything that reads them from c (a call, the interpreter) and at its single
   exit, reloaded after a call or the interpreter (which may have changed them). */

typedef struct { char *p; size_t len, cap; } sbuf;

static bool sb_put(sbuf *b, const char *s, size_t n)
{
    if (b->len + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 4096;
        char *q;
        while (cap < b->len + n + 1) cap *= 2;
        if (!(q = realloc(b->p, cap))) return false;
        b->p = q;
        b->cap = cap;
    }
    memcpy(b->p + b->len, s, n);
    b->len += n;
    b->p[b->len] = 0;
    return true;
}

static bool sb_str(sbuf *b, const char *s) { return sb_put(b, s, strlen(s)); }

static bool starts(const char *p, const char *w) { return strncmp(p, w, strlen(w)) == 0; }

/* the end of the statement starting at p (just past its ';') */
static const char *stmt_end(const char *p)
{
    const char *q = strchr(p, ';');
    return q ? q + 1 : p + strlen(p);
}

/* Which registers become locals: each sync (the entry, the exit, every call or interpreter step)
   costs a load and maybe a store per local, each access saves two host instructions; a register
   pays when it's accessed at least `factor` times per sync point (PEN_RECOMP_LOCALS overrides the
   factor for measurements; 0 turns locals off). */
static unsigned pick_locals(const char *body)
{
    unsigned acc[15] = {0}, syncs = 2, set = 0;
    double factor = 1.5;
    const char *env = getenv("PEN_RECOMP_LOCALS"), *p;
    if (env) factor = atof(env);
    if (factor <= 0) return 0;
    for (p = body; (p = strstr(p, "c->r[")) != NULL; p += 5) {
        unsigned long n = strtoul(p + 5, NULL, 10);
        if (n < 15) acc[n]++;
    }
    for (p = body; (p = strstr(p, "s_ = f_")) != NULL; p++) syncs++;
    for (p = body; (p = strstr(p, "s_ = pen_RT->call(c")) != NULL; p++) syncs++;
    for (p = body; (p = strstr(p, "FB(")) != NULL; p++) syncs++;
    for (unsigned n = 0; n < 15; n++)
        if (acc[n] >= factor * syncs) set |= 1u << n;
    return set;
}

/* body: the function's code after its declarations (c->r[n] everywhere). Writes the localised body
   to out, and the registers used and assigned to *used / *written (bit n = r[n]). */
static bool localize(const char *body, sbuf *out, unsigned *used, unsigned *written)
{
    sbuf a = {0};
    char st[400] = "", ld[400] = "";
    size_t sl = 0, ll = 0;
    const char *p;
    bool ok = true;
    unsigned locals = pick_locals(body);
    *used = *written = 0;
    /* 1: c->r[n] -> R[n] for n < 15 (r[15] stays: the interpreter's pc as it reads it); the text
       between candidates is copied in one piece (over a gigabyte of C goes through here) */
    for (p = body; *p && ok;) {
        const char *q = strstr(p, "c->r[");
        if (!q) { ok = sb_str(&a, p); break; }
        if (q > p) { ok = sb_put(&a, p, (size_t)(q - p)); p = q; }
        if (p[5] >= '0' && p[5] <= '9') {
            char *e;
            unsigned long n = strtoul(p + 5, &e, 10);
            if (*e == ']' && n < 15 && (locals & (1u << n))) {
                char r[16];
                snprintf(r, sizeof r, "R[%lu]", n);
                ok = sb_str(&a, r);
                *used |= 1u << n;
                if (e[1] == ' ' && e[2] == '=' && e[3] != '=') *written |= 1u << n;
                p = e + 1;
                continue;
            }
        }
        ok = sb_put(&a, p, 1);
        p++;
    }
    for (unsigned n = 0; n < 15; n++) {
        if (*written & (1u << n)) sl += (size_t)snprintf(st + sl, sizeof st - sl, "c->r[%u] = R[%u]; ", n, n);
        if (*used & (1u << n)) ll += (size_t)snprintf(ld + ll, sizeof ld - ll, " R[%u] = c->r[%u];", n, n);
    }
    /* 2: returns go to the one exit; calls and the interpreter see the registers in c */
    for (p = a.p ? a.p : ""; *p && ok;) {
        const char *q = strpbrk(p, "rsF");
        bool word;
        if (!q) { ok = sb_str(out, p); break; }
        if (q > p) { ok = sb_put(out, p, (size_t)(q - p)); p = q; }
        word = p == a.p || !(isalnum((unsigned char)p[-1]) || p[-1] == '_');
        if (word && starts(p, "return ")) {
            const char *v = p + 7, *e = stmt_end(p);
            if (starts(v, "s_;")) ok = sb_str(out, "goto out_;");
            else {
                ok = sb_str(out, "{ s_ = ") && sb_put(out, v, (size_t)(e - v)) && sb_str(out, " goto out_; }");
            }
            p = e;
        } else if (word && (starts(p, "s_ = f_") || starts(p, "s_ = pen_RT->call(c") || starts(p, "FB("))) {
            const char *e = stmt_end(p);
            ok = sb_str(out, st) && sb_put(out, p, (size_t)(e - p)) && sb_str(out, ld);
            p = e;
        } else {
            ok = sb_put(out, p, 1);
            p++;
        }
    }
    free(a.p);
    return ok;
}

static void reg_list(char *buf, size_t cap, unsigned set, bool store)
{
    size_t l = 0;
    buf[0] = 0;
    for (unsigned n = 0; n < 15 && l < cap; n++)
        if (set & (1u << n))
            l += (size_t)snprintf(buf + l, cap - l, store ? " c->r[%u] = R[%u];" : " R[%u] = c->r[%u];", n, n);
}

static int cmp_entry(const void *a, const void *b)
{
    const uint32_t *x = a, *y = b;
    if (x[0] != y[0]) return x[0] < y[0] ? -1 : 1;
    return x[2] < y[2] ? -1 : x[2] > y[2];   /* the function's own entry first */
}

bool cg_generate(const cg_module *m, const char *out_dir, char ***files_out, cg_stats *st, char *msg, size_t cap)
{
    analysis an;
    emitter e;
    sbuf body = {0}, local = {0};
    uint32_t *member = NULL, *ent = NULL, nent = 0;
    char **files = NULL;
    int nfiles = 0, per = m->funcs_per_file > 0 ? m->funcs_per_file : 400;
    bool ok = false;

    memset(&an, 0, sizeof an);
    memset(&e, 0, sizeof e);
    memset(st, 0, sizeof *st);
    *files_out = NULL;
    an.m = m;
    an.base = m->text;
    an.count = m->text_size / 4;
    an.flags = calloc(an.count + 1, 1);
    an.stamp = calloc(an.count + 1, sizeof *an.stamp);
    member = calloc(an.count + 1, sizeof *member);
    if (!an.flags || !an.stamp || !member || !mem_ok(m->text, m->text_size, MEM_R)) {
        snprintf(msg, cap, "out of memory, or the code isn't loaded");
        goto out;
    }
    for (size_t k = 0; k < m->nentries; k++) queue_entry(&an, m->entries[k]);
    /* functions reached only through computed addresses (vtables, callbacks) are found by their
       prologue: PUSH {..., lr} or STR lr, [sp, #-4]! right after the previous function's last
       instruction (a return, a B, or a literal word); a third of the run-time hints were these */
    for (uint32_t k = 1; k < an.count; k++) {
        uint32_t w = ins_at(&an, an.base + 4 * k), p = ins_at(&an, an.base + 4 * k - 4);
        if ((w & 0xFFFF4000) != 0xE92D4000 && w != 0xE52DE004) continue;
        if ((p & 0xFFFF8000) == 0xE8BD8000 || (p & 0xFFFFFFF0) == 0xE12FFF10 || (p >> 24) == 0xEA ||
            p == 0xE49DF004 || (p >> 28) < 0xE)
            queue_entry(&an, an.base + 4 * k);
    }
    for (uint32_t w = 0; w < an.nwork; w++)   /* explore() queues more as it finds calls */
        if (!explore(&an, an.work[w])) { snprintf(msg, cap, "out of memory"); goto out; }
    /* what is still unclaimed and starts right after a function's last instruction (a return or
       a B) or after a literal pool is code nothing reached by a direct jump: a leaf or a stub
       called through a pointer (main 0x216718), or a case of a jump the analysis can't read.
       Make each such start an entry; what they reach can expose more, so repeat. */
    for (int pass = 0; pass < 8; pass++) {
        uint32_t from = an.nwork;
        for (uint32_t k = 1; k < an.count; k++) {
            uint32_t w = ins_at(&an, an.base + 4 * k), p = ins_at(&an, an.base + 4 * k - 4);
            bool exit_ = (p & 0xFFFF8000) == 0xE8BD8000 || (p & 0xFFFFFFF0) == 0xE12FFF10 || (p >> 24) == 0xEA ||
                         p == 0xE49DF004;
            if (an.stamp[k] || COND(w) != 0xE || w == 0xE7FFDEFE) continue;
            if ((an.stamp[k - 1] && exit_) || (!an.stamp[k - 1] && (p >> 28) < 0xE))
                queue_entry(&an, an.base + 4 * k);
        }
        if (an.nwork == from) break;
        for (uint32_t w = from; w < an.nwork; w++)
            if (!explore(&an, an.work[w])) { snprintf(msg, cap, "out of memory"); goto out; }
    }
    st->functions = (int)an.nfuncs;
    if (getenv("PEN_RECOMP_MAP")) {
        /* development: what the analysis found, one byte per instruction (0 not found, 1 in a
           function, 2 a block start, 3 a function entry), to see why run-time hints were missed */
        char path[PEN_PATH_MAX], name[96];
        FILE *fm;
        uint8_t *map = calloc(an.count + 1, 1);
        snprintf(name, sizeof name, "%s.map", m->name);
        if (map && fs_join(path, getenv("PEN_RECOMP_MAP"), name) && (fm = fs_open(path, "wb"))) {
            for (uint32_t f = 0; f < an.nfuncs; f++)
                for (uint32_t k = 0; k < an.funcs[f].n; k++) {
                    uint32_t x = an.funcs[f].insns[k];
                    uint8_t v = an.base + x * 4 == an.funcs[f].entry ? 3 : (an.flags[x] & F_LABEL) ? 2 : 1;
                    if (v > map[x]) map[x] = v;
                }
            fwrite(map, 1, an.count, fm);
            fclose(fm);
        }
        free(map);
    }

    /* the entry table: every block start of every function */
    for (uint32_t f = 0; f < an.nfuncs; f++)
        for (uint32_t k = 0; k < an.funcs[f].n; k++)
            if (an.flags[an.funcs[f].insns[k]] & F_LABEL || k == 0) nent++;
    ent = malloc((size_t)nent * 3 * sizeof *ent + 4);
    if (!ent) { snprintf(msg, cap, "out of memory"); goto out; }
    nent = 0;
    for (uint32_t f = 0; f < an.nfuncs; f++)
        for (uint32_t k = 0; k < an.funcs[f].n; k++) {
            uint32_t a = an.base + an.funcs[f].insns[k] * 4;
            if (!(an.flags[an.funcs[f].insns[k]] & F_LABEL) && a != an.funcs[f].entry) continue;
            ent[nent * 3] = a;
            ent[nent * 3 + 1] = an.funcs[f].entry;
            ent[nent * 3 + 2] = a == an.funcs[f].entry ? 0 : 1;
            nent++;
        }
    qsort(ent, nent, 3 * sizeof *ent, cmp_entry);

    if (!fs_mkdirs(out_dir)) { snprintf(msg, cap, "can't create %s", out_dir); goto out; }
    e.an = &an;
    e.member = member;
    e.st = st;
    for (uint32_t f0 = 0; f0 < an.nfuncs || nfiles == 0; f0 += (uint32_t)per) {
        char path[PEN_PATH_MAX], name[96];
        char **nf;
        FILE *fo;
        snprintf(name, sizeof name, "%s_%03d.c", m->name, nfiles);
        if (!fs_join(path, out_dir, name) || !(fo = fs_open(path, "wb"))) { snprintf(msg, cap, "can't write %s", name); goto out; }
        if (!(nf = realloc(files, (size_t)(nfiles + 1) * sizeof *nf)) || !(nf[nfiles] = malloc(strlen(path) + 1))) {
            fclose(fo);
            snprintf(msg, cap, "out of memory");
            goto out;
        }
        files = nf;
        strcpy(files[nfiles++], path);
        fputs(FILE_HEAD, fo);
        for (uint32_t f = 0; f < an.nfuncs; f++) fprintf(fo, "a32_stop f_%08X(a32_cpu *c);\n", an.funcs[f].entry);
        if (nfiles == 1) {
            /* the first file holds the module's table and its exported function */
            fprintf(fo, "const pen_rt *pen_RT;\nuint8_t *pen_M;\nconst uint8_t *pen_P;\n");
            fprintf(fo, "static const pen_entry pen_entries[%u] = {\n", nent ? nent : 1);
            {
                uint32_t written = 0, last = 0;
                for (uint32_t k = 0; k < nent; k++) {
                    if (written && ent[k * 3] == last) continue;   /* one function per address */
                    fprintf(fo, "    {0x%08Xu, f_%08X},\n", ent[k * 3], ent[k * 3 + 1]);
                    last = ent[k * 3];
                    written++;
                }
                if (!written) fprintf(fo, "    {0, 0},\n");
                st->entries = written;
                fprintf(fo, "};\nstatic const pen_module pen_mod = {PEN_MODULE_ABI, \"%s\", %u, pen_entries};\n", m->build_id, written);
            }
            fprintf(fo, "#if defined(_WIN32)\n__declspec(dllexport)\n#else\n__attribute__((visibility(\"default\")))\n#endif\n"
                         "const pen_module *pen_module_%s(const pen_rt *rt)\n"
                         "{\n    pen_RT = rt;\n    pen_M = rt->mem;\n    pen_P = rt->perm;\n    return &pen_mod;\n}\n", m->name);
        }
        for (uint32_t f = f0; f < an.nfuncs && f < f0 + (uint32_t)per; f++) {
            const func *fn = &an.funcs[f];
            e.fn = fn;
            e.me = f + 1;
            e.pending = 0;
            for (uint32_t k = 0; k < fn->n; k++) member[fn->insns[k]] = e.me;
            body.len = 0;
            fprintf(fo, "\na32_stop f_%08X(a32_cpu *c)\n{\n"
                        "    uint32_t m_, b_, a_, res_, x_, y_, off_, base_, ea_, ad_, v_, v0_, v1_, wb_, *p_, R[15];\n"
                        "    uint64_t r64_;\n    uint16_t h_;\n    uint8_t sc_;\n    a32_stop s_ = A32_OK;\n", fn->entry);
            sb_str(&body, "    switch (c->pc) {\n");
            for (uint32_t k = 0; k < fn->n; k++) {
                uint32_t a = an.base + fn->insns[k] * 4;
                char line[64];
                if ((an.flags[fn->insns[k]] & F_LABEL) || a == fn->entry) {
                    snprintf(line, sizeof line, "    case 0x%08Xu: goto L_%08X;\n", a, a);
                    sb_str(&body, line);
                }
            }
            sb_str(&body, "    default: return A32_OK;\n    }\n");
            for (uint32_t k = 0; k < fn->n; k++) {
                uint32_t a = an.base + fn->insns[k] * 4, next = k + 1 < fn->n ? an.base + fn->insns[k + 1] * 4 : 0;
                bool falls;
                e.len = 0;
                if ((an.flags[fn->insns[k]] & F_LABEL) || a == fn->entry) {   /* code jumps here: count first */
                    flush_steps(&e, (int)e.pending, "    ");
                    e.pending = 0;
                }
                out(&e, "L_%08X: ;\n", a);
                falls = emit_insn(&e, a, mem_rd32(a));
                if (e.len && !sb_put(&body, e.buf, e.len)) { fclose(fo); snprintf(msg, cap, "out of memory"); goto out; }
                st->instructions++;
                if (falls && next != a + 4) {   /* the code goes on outside this function */
                    char line[96];
                    if (e.pending) { snprintf(line, sizeof line, "    c->steps += %u;\n", e.pending); sb_str(&body, line); }
                    e.pending = 0;
                    if (in_fn(&e, a + 4)) snprintf(line, sizeof line, "    goto L_%08X;\n", a + 4);
                    else snprintf(line, sizeof line, "    c->pc = 0x%08Xu; return A32_OK;\n", a + 4);
                    sb_str(&body, line);
                }
            }
            {
                unsigned used, written;
                char regs[400];
                local.len = 0;
                if (!body.p || !localize(body.p, &local, &used, &written)) { fclose(fo); snprintf(msg, cap, "out of memory"); goto out; }
                reg_list(regs, sizeof regs, used, false);
                fprintf(fo, "   %s\n", regs);
                fwrite(local.p, 1, local.len, fo);
                reg_list(regs, sizeof regs, written, true);
                /* every memory fault in the function ends here (fault() set pc and the instruction) */
                fprintf(fo, "    goto out_;\nfault_:\n    c->fault_addr = ad_; c->r[15] = c->pc; s_ = A32_FAULT;\n"
                            "out_:%s\n    return s_;\n}\n", regs);
            }
        }
        if (fclose(fo) != 0) { snprintf(msg, cap, "can't write %s", name); goto out; }
        if (an.nfuncs == 0) break;
    }
    st->files = nfiles;
    *files_out = files;
    files = NULL;
    ok = true;
out:
    if (files) {
        for (int k = 0; k < nfiles; k++) free(files[k]);
        free(files);
    }
    for (uint32_t f = 0; f < an.nfuncs; f++) free(an.funcs[f].insns);
    free(an.funcs);
    free(an.work);
    free(an.flags);
    free(an.stamp);
    free(member);
    free(ent);
    free(e.buf);
    free(body.p);
    free(local.p);
    return ok;
}
