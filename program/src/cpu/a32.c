/* A32 interpreter. Encodings follow the ARMv8 AArch32 / ARMv7-A reference: the integer set,
   VFP, exclusives and the user-mode system registers. NEON and Thumb come in a32_neon.c and
   t32.c as the games need them. */
#include "cpu/a32.h"

#include "cpu/a32_ops.h"
#include "hos/memory.h"

#include <math.h>
#include <string.h>

#ifdef _MSC_VER
#include <intrin.h>
#endif

/* ---- helpers ---- */

static inline uint32_t ror32(uint32_t v, uint32_t n)
{
    n &= 31;
    return n ? (v >> n) | (v << (32 - n)) : v;
}

static inline uint32_t popcount16(uint32_t v)
{
    uint32_t n = 0;
    for (; v; v &= v - 1)
        n++;
    return n;
}

static inline uint32_t add_c(uint32_t a, uint32_t b, uint32_t cin, uint8_t *co, uint8_t *vo)
{
    uint64_t r = (uint64_t)a + b + cin;
    uint32_t res = (uint32_t)r;
    *co = (uint8_t)(r >> 32);
    *vo = (uint8_t)(((~(a ^ b)) & (a ^ res)) >> 31);
    return res;
}

static inline void fence(void)
{
#ifdef _MSC_VER
#if defined(_M_ARM64)
    __dmb(_ARM64_BARRIER_ISH);
#else
    _mm_mfence();
#endif
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

/* Compare-and-swap on guest memory: STREX succeeds only if memory still holds what LDREX read,
   which is how exclusives stay correct with one host thread per guest thread. */
static bool cas(uint32_t a, unsigned size, uint64_t expect, uint64_t val)
{
    void *p = g_mem + a;
#ifdef _MSC_VER
    switch (size) {
    case 1: return (uint8_t)_InterlockedCompareExchange8((volatile char *)p, (char)val, (char)expect) == (uint8_t)expect;
    case 2: return (uint16_t)_InterlockedCompareExchange16((volatile short *)p, (short)val, (short)expect) == (uint16_t)expect;
    case 4: return (uint32_t)_InterlockedCompareExchange((volatile long *)p, (long)val, (long)expect) == (uint32_t)expect;
    default: return (uint64_t)_InterlockedCompareExchange64((volatile long long *)p, (long long)val, (long long)expect) == expect;
    }
#else
    switch (size) {
    case 1: { uint8_t e = (uint8_t)expect; return __atomic_compare_exchange_n((uint8_t *)p, &e, (uint8_t)val, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); }
    case 2: { uint16_t e = (uint16_t)expect; return __atomic_compare_exchange_n((uint16_t *)p, &e, (uint16_t)val, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); }
    case 4: { uint32_t e = (uint32_t)expect; return __atomic_compare_exchange_n((uint32_t *)p, &e, (uint32_t)val, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); }
    default: { uint64_t e = expect; return __atomic_compare_exchange_n((uint64_t *)p, &e, val, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); }
    }
#endif
}

bool a32_cas(uint32_t a, unsigned size, uint64_t expect, uint64_t val) { return cas(a, size, expect, val); }
void a32_fence(void) { fence(); }

/* Guest memory with permission checks. */
static inline bool ld(a32_cpu *c, uint32_t a, void *out, uint32_t n)
{
    if (!mem_ok(a, n, MEM_R)) {
        c->fault_addr = a;
        return false;
    }
    memcpy(out, g_mem + a, n);
    return true;
}

static inline bool st(a32_cpu *c, uint32_t a, const void *in, uint32_t n)
{
    if (!mem_ok(a, n, MEM_W)) {
        c->fault_addr = a;
        return false;
    }
    memcpy(g_mem + a, in, n);
    return true;
}

static inline bool ld32(a32_cpu *c, uint32_t a, uint32_t *v) { return ld(c, a, v, 4); }
static inline bool st32(a32_cpu *c, uint32_t a, uint32_t v) { return st(c, a, &v, 4); }

/* BXWritePC / LoadWritePC: bit 0 selects Thumb. */
static inline void bx_write(a32_cpu *c, uint32_t a)
{
    if (a & 1) {
        c->thumb = true;
        c->pc = a & ~1u;
    } else {
        c->pc = a & ~3u;
    }
}

static bool cond_pass(const a32_cpu *c, uint32_t cond)
{
    switch (cond) {
    case 0: return c->z;
    case 1: return !c->z;
    case 2: return c->c;
    case 3: return !c->c;
    case 4: return c->n;
    case 5: return !c->n;
    case 6: return c->v;
    case 7: return !c->v;
    case 8: return c->c && !c->z;
    case 9: return !c->c || c->z;
    case 10: return c->n == c->v;
    case 11: return c->n != c->v;
    case 12: return !c->z && c->n == c->v;
    case 13: return c->z || c->n != c->v;
    default: return true;
    }
}

/* Shifter. by_reg: amount comes from a register (0 means no shift; >= 32 is meaningful). */
static uint32_t shift_c(uint32_t v, uint32_t type, uint32_t amt, uint8_t cin, uint8_t *co, bool by_reg)
{
    if (!by_reg) {
        if (type == 0 && amt == 0) { *co = cin; return v; }
        if ((type == 1 || type == 2) && amt == 0) amt = 32;
        if (type == 3 && amt == 0) { *co = (uint8_t)(v & 1); return (v >> 1) | ((uint32_t)cin << 31); }
    } else if (amt == 0) {
        *co = cin;
        return v;
    }
    switch (type) {
    case 0:
        if (amt < 32) { *co = (uint8_t)((v >> (32 - amt)) & 1); return v << amt; }
        *co = amt == 32 ? (uint8_t)(v & 1) : 0;
        return 0;
    case 1:
        if (amt < 32) { *co = (uint8_t)((v >> (amt - 1)) & 1); return v >> amt; }
        *co = amt == 32 ? (uint8_t)(v >> 31) : 0;
        return 0;
    case 2:
        if (amt < 32) { *co = (uint8_t)((v >> (amt - 1)) & 1); return (uint32_t)((int32_t)v >> amt); }
        *co = (uint8_t)(v >> 31);
        return (v >> 31) ? ~0u : 0;
    default:
        amt &= 31;
        if (amt == 0) { *co = (uint8_t)(v >> 31); return v; }
        v = ror32(v, amt);
        *co = (uint8_t)(v >> 31);
        return v;
    }
}

static uint32_t shift(uint32_t v, uint32_t type, uint32_t amt, uint8_t cin)
{
    uint8_t co;
    return shift_c(v, type, amt, cin, &co, false);
}

uint32_t a32_cpsr(const a32_cpu *c)
{
    return (uint32_t)c->n << 31 | (uint32_t)c->z << 30 | (uint32_t)c->c << 29 | (uint32_t)c->v << 28 |
           (uint32_t)c->q << 27 | (uint32_t)(c->ge & 15) << 16 | (uint32_t)c->thumb << 5 | 0x10;
}

void a32_set_cpsr(a32_cpu *c, uint32_t v)
{
    c->n = (uint8_t)(v >> 31 & 1);
    c->z = (uint8_t)(v >> 30 & 1);
    c->c = (uint8_t)(v >> 29 & 1);
    c->v = (uint8_t)(v >> 28 & 1);
    c->q = (uint8_t)(v >> 27 & 1);
    c->ge = (uint8_t)(v >> 16 & 15);
    c->thumb = (v >> 5) & 1;
}

static uint32_t get_fpscr(const a32_cpu *c)
{
    return (c->fpscr & 0x0FFFFFFF) | (uint32_t)c->fn << 31 | (uint32_t)c->fz << 30 | (uint32_t)c->fc << 29 | (uint32_t)c->fv << 28;
}

static void set_fpscr(a32_cpu *c, uint32_t v)
{
    c->fpscr = v & 0x0FFFFFFF;
    c->fn = (uint8_t)(v >> 31 & 1);
    c->fz = (uint8_t)(v >> 30 & 1);
    c->fc = (uint8_t)(v >> 29 & 1);
    c->fv = (uint8_t)(v >> 28 & 1);
}

void a32_reset(a32_cpu *c)
{
    memset(c, 0, sizeof *c);
    c->fpscr = 0;
}

/* ---- data processing ---- */

static a32_stop exec_dp(a32_cpu *c, uint32_t i, bool imm)
{
    uint32_t op = (i >> 21) & 15, s = (i >> 20) & 1, rn = (i >> 16) & 15, rd = (i >> 12) & 15;
    uint32_t a = c->r[rn], b, res = 0;
    uint8_t sc = c->c, cf, vf = c->v;
    bool write = true, arith = false;
    if (imm) {
        uint32_t rot = (i >> 7) & 0x1E;
        b = ror32(i & 0xFF, rot);
        if (rot)
            sc = (uint8_t)(b >> 31);
    } else if (i & 0x10) {
        b = shift_c(c->r[i & 15], (i >> 5) & 3, c->r[(i >> 8) & 15] & 0xFF, c->c, &sc, true);
    } else {
        b = shift_c(c->r[i & 15], (i >> 5) & 3, (i >> 7) & 31, c->c, &sc, false);
    }
    cf = sc;
    switch (op) {
    case 0: res = a & b; break;
    case 1: res = a ^ b; break;
    case 2: res = add_c(a, ~b, 1, &cf, &vf); arith = true; break;
    case 3: res = add_c(b, ~a, 1, &cf, &vf); arith = true; break;
    case 4: res = add_c(a, b, 0, &cf, &vf); arith = true; break;
    case 5: res = add_c(a, b, c->c, &cf, &vf); arith = true; break;
    case 6: res = add_c(a, ~b, c->c, &cf, &vf); arith = true; break;
    case 7: res = add_c(b, ~a, c->c, &cf, &vf); arith = true; break;
    case 8: res = a & b; write = false; break;
    case 9: res = a ^ b; write = false; break;
    case 10: res = add_c(a, ~b, 1, &cf, &vf); arith = true; write = false; break;
    case 11: res = add_c(a, b, 0, &cf, &vf); arith = true; write = false; break;
    case 12: res = a | b; break;
    case 13: res = b; break;
    case 14: res = a & ~b; break;
    default: res = ~b; break;
    }
    if (write) {
        if (rd == 15) {
            if (s)
                return A32_UNDEF;   /* exception return: never in user code */
            bx_write(c, res);
            return A32_OK;
        }
        c->r[rd] = res;
    }
    if (s) {
        c->n = (uint8_t)(res >> 31);
        c->z = res == 0;
        c->c = cf;
        if (arith)
            c->v = vf;
    }
    return A32_OK;
}

static void msr_flags(a32_cpu *c, uint32_t mask, uint32_t v)
{
    if (mask & 8) {
        c->n = (uint8_t)(v >> 31 & 1);
        c->z = (uint8_t)(v >> 30 & 1);
        c->c = (uint8_t)(v >> 29 & 1);
        c->v = (uint8_t)(v >> 28 & 1);
        c->q = (uint8_t)(v >> 27 & 1);
    }
    if (mask & 4)
        c->ge = (uint8_t)(v >> 16 & 15);
}

static int32_t half(uint32_t v, bool top) { return top ? (int16_t)(v >> 16) : (int16_t)v; }

static a32_stop exec_misc(a32_cpu *c, uint32_t i)
{
    uint32_t op = (i >> 21) & 3, op2 = (i >> 4) & 7;
    uint32_t rd = (i >> 12) & 15, rm = i & 15;
    if (i & 0x80) {
        /* halfword multiplies: Rd 19..16, Ra 15..12, Rm 11..8, Rn 3..0 */
        uint32_t d = (i >> 16) & 15, ra = (i >> 12) & 15, m = (i >> 8) & 15, n = i & 15;
        bool x = (i >> 5) & 1, y = (i >> 6) & 1;
        int64_t p;
        switch (op) {
        case 0: { /* SMLAxy */
            int64_t r = (int64_t)half(c->r[n], x) * half(c->r[m], y) + (int32_t)c->r[ra];
            if (r != (int32_t)r) c->q = 1;
            c->r[d] = (uint32_t)r;
            return A32_OK;
        }
        case 1: /* SMLAWy / SMULWy */
            p = ((int64_t)(int32_t)c->r[n] * half(c->r[m], y)) >> 16;
            if (!x) {
                int64_t r = p + (int32_t)c->r[ra];
                if (r != (int32_t)r) c->q = 1;
                p = r;
            }
            c->r[d] = (uint32_t)p;
            return A32_OK;
        case 2: { /* SMLALxy: RdHi 19..16, RdLo 15..12 */
            uint64_t acc = (uint64_t)c->r[d] << 32 | c->r[ra];
            acc += (uint64_t)((int64_t)half(c->r[n], x) * half(c->r[m], y));
            c->r[ra] = (uint32_t)acc;
            c->r[d] = (uint32_t)(acc >> 32);
            return A32_OK;
        }
        default: /* SMULxy */
            c->r[d] = (uint32_t)(half(c->r[n], x) * half(c->r[m], y));
            return A32_OK;
        }
    }
    switch (op2) {
    case 0:
        if (op & 1) {   /* MSR (register), APSR only */
            msr_flags(c, (i >> 18) & 3 ? (i >> 16) & 15 : 0, c->r[rm]);
            return A32_OK;
        }
        c->r[rd] = a32_cpsr(c);   /* MRS */
        return A32_OK;
    case 1:
        if (op == 1) { bx_write(c, c->r[rm]); return A32_OK; }
        if (op == 3) {
            uint32_t v = c->r[rm], n = 0;
            if (!v) n = 32;
            else while (!(v & 0x80000000u)) { v <<= 1; n++; }
            c->r[rd] = n;
            return A32_OK;
        }
        return A32_UNDEF;
    case 2:
        if (op == 1) { bx_write(c, c->r[rm]); return A32_OK; }   /* BXJ behaves as BX */
        return A32_UNDEF;
    case 3:
        if (op == 1) {
            uint32_t t = c->r[rm];
            c->r[14] = c->pc;
            bx_write(c, t);
            return A32_OK;
        }
        return A32_UNDEF;
    case 5: /* QADD QSUB QDADD QDSUB: Rd 15..12, Rn 19..16, Rm 3..0 */
        c->r[rd] = a32o_qadd(c, c->r[(i >> 16) & 15], c->r[rm], op);
        return A32_OK;
    case 7:
        if (op == 1) { c->svc_imm = (i >> 4 & 0xFFF0) | (i & 15); return A32_BKPT; }
        return A32_UNDEF;
    default:
        return A32_UNDEF;
    }
}

/* ---- multiplies ---- */

static a32_stop exec_mul(a32_cpu *c, uint32_t i)
{
    uint32_t op = (i >> 21) & 7, s = (i >> 20) & 1;
    uint32_t hi = (i >> 16) & 15, lo = (i >> 12) & 15, m = (i >> 8) & 15, n = i & 15;
    uint32_t rn = c->r[n], rm = c->r[m];
    uint64_t r64;
    uint32_t r;
    switch (op) {
    case 0: r = rn * rm; c->r[hi] = r; break;
    case 1: r = rn * rm + c->r[lo]; c->r[hi] = r; break;
    case 2: /* UMAAL */
        r64 = (uint64_t)rn * rm + c->r[lo] + c->r[hi];
        c->r[lo] = (uint32_t)r64;
        c->r[hi] = (uint32_t)(r64 >> 32);
        return A32_OK;
    case 3: c->r[hi] = c->r[lo] - rn * rm; return A32_OK;
    case 4: r64 = (uint64_t)rn * rm; goto long_res;
    case 5: r64 = (uint64_t)rn * rm + ((uint64_t)c->r[hi] << 32 | c->r[lo]); goto long_res;
    case 6: r64 = (uint64_t)((int64_t)(int32_t)rn * (int32_t)rm); goto long_res;
    default: r64 = (uint64_t)((int64_t)(int32_t)rn * (int32_t)rm) + ((uint64_t)c->r[hi] << 32 | c->r[lo]); goto long_res;
    }
    if (s) {
        c->n = (uint8_t)(r >> 31);
        c->z = r == 0;
    }
    return A32_OK;
long_res:
    c->r[lo] = (uint32_t)r64;
    c->r[hi] = (uint32_t)(r64 >> 32);
    if (s) {
        c->n = (uint8_t)(r64 >> 63);
        c->z = r64 == 0;
    }
    return A32_OK;
}

/* ---- synchronisation: SWP, LDREX/STREX family ---- */

static a32_stop exec_sync(a32_cpu *c, uint32_t i)
{
    uint32_t rn = (i >> 16) & 15, rt = (i >> 12) & 15, a = c->r[rn];
    static const unsigned sizes[4] = {4, 8, 1, 2};
    if (!(i & (1u << 23))) {   /* SWP / SWPB */
        unsigned size = (i & (1u << 22)) ? 1 : 4;
        uint32_t old = 0, val = c->r[i & 15];
        if (!mem_ok(a, size, MEM_R | MEM_W)) { c->fault_addr = a; return A32_FAULT; }
        memcpy(&old, g_mem + a, size);
        memcpy(g_mem + a, &val, size);
        c->r[rt] = old;
        return A32_OK;
    }
    unsigned size = sizes[(i >> 21) & 3];
    /* LDREXD / STREXD with an odd or the last register (unpredictable): undefined here, as they'd
       reach past r15 */
    if (size == 8 && (((i & (1u << 20)) ? rt : (i & 15)) & 1 || ((i & (1u << 20)) ? rt : (i & 15)) == 14) && ((i >> 8) & 3) != 0)
        return A32_UNDEF;
    if (((i >> 8) & 3) == 0) {   /* ARMv8 LDA / STL (and byte, halfword): ordered, not exclusive */
        uint32_t v = 0;
        if (size == 8) return A32_UNDEF;
        fence();
        if (i & (1u << 20)) {
            if (!ld(c, a, &v, size)) return A32_FAULT;
            c->r[rt] = v;
        } else {
            v = c->r[i & 15];
            if (!st(c, a, &v, size)) return A32_FAULT;
        }
        fence();
        return A32_OK;
    }
    if (((i >> 8) & 3) == 2) fence();   /* LDAEX / STLEX: exclusive with ordering */
    if (i & (1u << 20)) {   /* LDREX* */
        uint64_t v = 0;
        if (!ld(c, a, &v, size))
            return A32_FAULT;
        c->excl_addr = a;
        c->excl_valid = true;
        if (size == 8) {
            c->r[rt] = (uint32_t)v;
            c->r[rt + 1] = (uint32_t)(v >> 32);
        } else {
            c->r[rt] = (uint32_t)v;
        }
        /* remember the value for the compare-and-swap in STREX */
        c->excl_val = v;
        return A32_OK;
    } else {               /* STREX*: Rd 15..12 status, Rt 3..0 */
        uint32_t t = i & 15;
        uint64_t v = size == 8 ? ((uint64_t)c->r[t + 1] << 32 | c->r[t]) : c->r[t];
        bool ok = false;
        if (!mem_ok(a, size, MEM_W)) { c->fault_addr = a; return A32_FAULT; }
        if (c->excl_valid && c->excl_addr == a)
            ok = cas(a, size, c->excl_val, v);
        c->excl_valid = false;
        c->r[rt] = ok ? 0 : 1;
        return A32_OK;
    }
}

/* ---- loads and stores ---- */

/* LDRH STRH LDRSB LDRSH LDRD STRD */
static a32_stop exec_extra_ls(a32_cpu *c, uint32_t i)
{
    bool p = (i >> 24) & 1, u = (i >> 23) & 1, w = (i >> 21) & 1, l = (i >> 20) & 1;
    uint32_t rn = (i >> 16) & 15, rt = (i >> 12) & 15, op2 = (i >> 5) & 3;
    uint32_t off = (i & (1u << 22)) ? ((i >> 4) & 0xF0) | (i & 15) : c->r[i & 15];
    uint32_t base = c->r[rn], ea = u ? base + off : base - off, a = p ? ea : base;
    if (op2 == 1) {
        if (l) {
            uint16_t v;
            if (!ld(c, a, &v, 2)) return A32_FAULT;
            if (!p || w) c->r[rn] = ea;
            c->r[rt] = v;
        } else {
            uint16_t v = (uint16_t)c->r[rt];
            if (!st(c, a, &v, 2)) return A32_FAULT;
            if (!p || w) c->r[rn] = ea;
        }
    } else if (l) {   /* LDRSB / LDRSH */
        if (op2 == 2) {
            int8_t v;
            if (!ld(c, a, &v, 1)) return A32_FAULT;
            if (!p || w) c->r[rn] = ea;
            c->r[rt] = (uint32_t)(int32_t)v;
        } else {
            int16_t v;
            if (!ld(c, a, &v, 2)) return A32_FAULT;
            if (!p || w) c->r[rn] = ea;
            c->r[rt] = (uint32_t)(int32_t)v;
        }
    } else if (rt & 1) {
        return A32_UNDEF;   /* LDRD / STRD with an odd register: unpredictable (r15 would reach past the registers) */
    } else if (op2 == 2) {   /* LDRD */
        uint32_t v[2];
        if (!ld(c, a, v, 8)) return A32_FAULT;
        if (!p || w) c->r[rn] = ea;
        c->r[rt] = v[0];
        if (rt + 1 == 15) bx_write(c, v[1]);
        else c->r[rt + 1] = v[1];
    } else {   /* STRD */
        uint32_t v[2] = {c->r[rt], c->r[(rt + 1) & 15]};
        if (!st(c, a, v, 8)) return A32_FAULT;
        if (!p || w) c->r[rn] = ea;
    }
    return A32_OK;
}

/* LDR STR LDRB STRB */
static a32_stop exec_ls(a32_cpu *c, uint32_t i, bool reg)
{
    bool p = (i >> 24) & 1, u = (i >> 23) & 1, b = (i >> 22) & 1, w = (i >> 21) & 1, l = (i >> 20) & 1;
    uint32_t rn = (i >> 16) & 15, rt = (i >> 12) & 15;
    uint32_t off = reg ? shift(c->r[i & 15], (i >> 5) & 3, (i >> 7) & 31, c->c) : i & 0xFFF;
    uint32_t base = c->r[rn], ea = u ? base + off : base - off, a = p ? ea : base;
    if (l) {
        uint32_t v = 0;
        if (!ld(c, a, &v, b ? 1 : 4)) return A32_FAULT;
        if (!p || w) c->r[rn] = ea;
        if (rt == 15) bx_write(c, v);
        else c->r[rt] = v;
    } else {
        uint32_t v = c->r[rt];
        if (!st(c, a, &v, b ? 1 : 4)) return A32_FAULT;
        if (!p || w) c->r[rn] = ea;
    }
    return A32_OK;
}

/* LDM STM PUSH POP */
static a32_stop exec_ldm(a32_cpu *c, uint32_t i)
{
    bool p = (i >> 24) & 1, u = (i >> 23) & 1, w = (i >> 21) & 1, l = (i >> 20) & 1;
    uint32_t rn = (i >> 16) & 15, list = i & 0xFFFF, n = popcount16(list);
    uint32_t base = c->r[rn], a, wb, vals[16];
    int k = 0;
    if (i & (1u << 22))
        return A32_UNDEF;   /* user-bank / exception-return forms */
    if (u) { a = base + (p ? 4 : 0); wb = base + 4 * n; }
    else   { a = base - 4 * n + (p ? 0 : 4); wb = base - 4 * n; }
    if (l) {
        if (!ld(c, a, vals, 4 * n)) return A32_FAULT;
        if (w) c->r[rn] = wb;
        for (uint32_t r = 0; r < 16; r++) {
            if (!(list >> r & 1)) continue;
            if (r == 15) bx_write(c, vals[k]);
            else c->r[r] = vals[k];
            k++;
        }
    } else {
        for (uint32_t r = 0; r < 16; r++)
            if (list >> r & 1)
                vals[k++] = c->r[r];
        if (!st(c, a, vals, 4 * n)) return A32_FAULT;
        if (w) c->r[rn] = wb;
    }
    return A32_OK;
}

/* ---- media instructions ---- */

/* SADD16 UQSUB8 SHADD16 ... (a32_ops.h) */
static a32_stop exec_parallel(a32_cpu *c, uint32_t i)
{
    uint32_t prefix = (i >> 20) & 7, op = (i >> 5) & 7;
    if (!a32o_parallel_ok(prefix, op))
        return A32_UNDEF;
    c->r[(i >> 12) & 15] = a32o_parallel(c, prefix, op, c->r[(i >> 16) & 15], c->r[i & 15]);
    return A32_OK;
}

static uint32_t extend(uint32_t v, uint32_t rot, int kind)
{
    v = ror32(v, rot * 8);
    switch (kind) {
    case 0: return (uint32_t)(int32_t)(int8_t)v;
    case 1: return (uint32_t)(int32_t)(int16_t)v;
    case 2: return v & 0xFF;
    case 3: return v & 0xFFFF;
    case 4: return a32o_sxtb16(v);   /* SXTB16 */
    default: return v & 0x00FF00FF;   /* UXTB16 */
    }
}

static a32_stop exec_media(a32_cpu *c, uint32_t i)
{
    uint32_t op1 = (i >> 20) & 0x1F, op2 = (i >> 5) & 7;
    uint32_t rn = (i >> 16) & 15, rd = (i >> 12) & 15, rm = i & 15, rs = (i >> 8) & 15;
    uint32_t rot = (i >> 10) & 3;

    if ((op1 & 0x18) == 0)
        return exec_parallel(c, i);

    if ((op1 & 0x18) == 0x08) {
        int ext = -1;
        if (op1 == 0x08 && !(op2 & 1)) {   /* PKHBT / PKHTB */
            uint32_t sh = (i >> 7) & 31, a = c->r[rn];
            if (op2 & 2) {
                uint32_t b = shift(c->r[rm], 2, sh, c->c);
                c->r[rd] = (a & 0xFFFF0000) | (b & 0xFFFF);
            } else {
                uint32_t b = c->r[rm] << sh;
                c->r[rd] = (a & 0xFFFF) | (b & 0xFFFF0000);
            }
            return A32_OK;
        }
        if (op1 == 0x08 && op2 == 3) ext = 4;
        else if (op1 == 0x08 && op2 == 5) {   /* SEL */
            c->r[rd] = a32o_sel(c->ge, c->r[rn], c->r[rm]);
            return A32_OK;
        } else if ((op1 & 0x1A) == 0x0A && !(op2 & 1)) {   /* SSAT / USAT */
            uint32_t sh = (i >> 7) & 31;
            int32_t v = (int32_t)((i & 0x40) ? shift(c->r[rm], 2, sh, c->c) : c->r[rm] << sh);
            c->r[rd] = a32o_ssat(c, v, (i >> 16) & 31, (op1 & 4) != 0);
            return A32_OK;
        } else if ((op1 == 0x0A || op1 == 0x0E) && op2 == 1) {   /* SSAT16 / USAT16 */
            c->r[rd] = a32o_ssat16(c, c->r[rm], (i >> 16) & 15, op1 == 0x0E);
            return A32_OK;
        } else if (op1 == 0x0A && op2 == 3) ext = 0;
        else if (op1 == 0x0B && op2 == 3) ext = 1;
        else if (op1 == 0x0C && op2 == 3) ext = 5;
        else if (op1 == 0x0E && op2 == 3) ext = 2;
        else if (op1 == 0x0F && op2 == 3) ext = 3;
        else if (op1 == 0x0B && op2 == 1) { uint32_t v = c->r[rm]; c->r[rd] = v >> 24 | (v >> 8 & 0xFF00) | (v << 8 & 0xFF0000) | v << 24; return A32_OK; }
        else if (op1 == 0x0B && op2 == 5) { uint32_t v = c->r[rm]; c->r[rd] = (v >> 8 & 0x00FF00FF) | (v << 8 & 0xFF00FF00); return A32_OK; }
        else if (op1 == 0x0F && op2 == 5) { uint32_t v = c->r[rm]; c->r[rd] = (uint32_t)(int32_t)(int16_t)((v >> 8 & 0xFF) | (v << 8 & 0xFF00)); return A32_OK; }
        else if (op1 == 0x0F && op2 == 1) {
            uint32_t v = c->r[rm], r = 0;
            for (int k = 0; k < 32; k++) r |= ((v >> k) & 1) << (31 - k);
            c->r[rd] = r;
            return A32_OK;
        }
        if (ext < 0)
            return A32_UNDEF;
        {
            uint32_t v = extend(c->r[rm], rot, ext);
            if (rn != 15)
                v = ext >= 4 ? a32o_add16x2(c->r[rn], v) : c->r[rn] + v;
            c->r[rd] = v;
        }
        return A32_OK;
    }

    if ((op1 & 0x18) == 0x10) {
        /* signed multiplies and divides: Rd 19..16, Ra 15..12, Rm 11..8, Rn 3..0 */
        uint32_t d = rn, ra = rd, m = rs, n = rm;
        uint32_t vn = c->r[n], vm = c->r[m];
        if (op1 == 0x11 && op2 == 0) {
            int32_t x = (int32_t)vn, y = (int32_t)vm;
            c->r[d] = y == 0 ? 0 : (x == INT32_MIN && y == -1) ? (uint32_t)x : (uint32_t)(x / y);
            return A32_OK;
        }
        if (op1 == 0x13 && op2 == 0) {
            c->r[d] = vm == 0 ? 0 : vn / vm;
            return A32_OK;
        }
        if (op1 == 0x10 || op1 == 0x14) {   /* SMLAD SMLSD SMUAD SMUSD SMLALD SMLSLD */
            if (op2 & 4) return A32_UNDEF;
            int64_t sum = a32o_dual(vn, vm, op2);
            if (op1 == 0x14) {
                uint64_t acc = ((uint64_t)c->r[d] << 32 | c->r[ra]) + (uint64_t)sum;
                c->r[ra] = (uint32_t)acc;
                c->r[d] = (uint32_t)(acc >> 32);
                return A32_OK;
            }
            if (ra != 15) sum += (int32_t)c->r[ra];
            if (sum != (int32_t)sum) c->q = 1;
            c->r[d] = (uint32_t)sum;
            return A32_OK;
        }
        if (op1 == 0x15) {   /* SMMLA SMMUL SMMLS (R: round) */
            int64_t prod = (int64_t)(int32_t)vn * (int32_t)vm, acc;
            int64_t round = (op2 & 1) ? 0x80000000ll : 0;
            if ((op2 & 6) == 0) acc = (ra == 15 ? 0 : (int64_t)((uint64_t)c->r[ra] << 32)) + prod;
            else if ((op2 & 6) == 6) acc = (int64_t)((uint64_t)c->r[ra] << 32) - prod;
            else return A32_UNDEF;
            c->r[d] = (uint32_t)((uint64_t)(acc + round) >> 32);
            return A32_OK;
        }
        return A32_UNDEF;
    }

    if (op1 == 0x18 && op2 == 0) {   /* USAD8 / USADA8 */
        uint32_t s = a32o_usad8(c->r[rm], c->r[rs]);
        if (rd != 15) s += c->r[rd];
        c->r[rn] = s;
        return A32_OK;
    }
    {
        uint32_t lsb = (i >> 7) & 31, w = (i >> 16) & 31;
        if ((op1 & 0x1E) == 0x1A && (op2 & 3) == 2) {   /* SBFX */
            if (lsb + w > 31) return A32_UNDEF;
            c->r[rd] = (uint32_t)((int32_t)(c->r[rm] << (31 - (lsb + w))) >> (31 - w));
            return A32_OK;
        }
        if ((op1 & 0x1E) == 0x1E && (op2 & 3) == 2) {   /* UBFX */
            if (lsb + w > 31) return A32_UNDEF;
            c->r[rd] = (c->r[rm] >> lsb) & (uint32_t)(((uint64_t)1 << (w + 1)) - 1);
            return A32_OK;
        }
        if ((op1 & 0x1E) == 0x1C && (op2 & 3) == 0) {   /* BFC / BFI (w is msb here) */
            if (w < lsb) return A32_UNDEF;
            uint32_t mask = (uint32_t)((((uint64_t)1 << (w - lsb + 1)) - 1) << lsb);
            uint32_t src = rm == 15 ? 0 : c->r[rm] << lsb;
            c->r[rd] = (c->r[rd] & ~mask) | (src & mask);
            return A32_OK;
        }
    }
    return A32_UNDEF;
}

/* ---- VFP ---- */

/* Register fields: single = Vx:bit, double = bit:Vx. */
static inline uint32_t vd_s(uint32_t i) { return ((i >> 11) & 0x1E) | ((i >> 22) & 1); }
static inline uint32_t vd_d(uint32_t i) { return ((i >> 18) & 0x10) | ((i >> 12) & 15); }
static inline uint32_t vn_s(uint32_t i) { return ((i >> 15) & 0x1E) | ((i >> 7) & 1); }
static inline uint32_t vn_d(uint32_t i) { return ((i >> 3) & 0x10) | ((i >> 16) & 15); }
static inline uint32_t vm_s(uint32_t i) { return ((i << 1) & 0x1E) | ((i >> 5) & 1); }
static inline uint32_t vm_d(uint32_t i) { return ((i >> 1) & 0x10) | (i & 15); }

static double round_mode(double v, uint32_t mode)
{
    switch (mode) {
    case 0: return nearbyint(v);
    case 1: return ceil(v);
    case 2: return floor(v);
    default: return trunc(v);
    }
}

double a32_round(double v, uint32_t mode) { return round_mode(v, mode); }

/* Float to integer with the ARM rules: NaN gives 0, out-of-range values saturate. */
static uint32_t fp_to_int(double v, bool sign, uint32_t mode)
{
    if (isnan(v))
        return 0;
    v = round_mode(v, mode);
    if (sign) {
        if (v >= 2147483647.0) return 0x7FFFFFFF;
        if (v <= -2147483648.0) return 0x80000000u;
        return (uint32_t)(int32_t)v;
    }
    if (v >= 4294967295.0) return 0xFFFFFFFFu;
    if (v <= 0) return 0;
    return (uint32_t)v;
}

static void fp_compare(a32_cpu *c, double a, double b)
{
    if (isnan(a) || isnan(b)) { c->fn = 0; c->fz = 0; c->fc = 1; c->fv = 1; }
    else if (a == b) { c->fn = 0; c->fz = 1; c->fc = 1; c->fv = 0; }
    else if (a < b) { c->fn = 1; c->fz = 0; c->fc = 0; c->fv = 0; }
    else { c->fn = 0; c->fz = 0; c->fc = 1; c->fv = 0; }
}

/* Same expression in single and double precision, so each rounds like the hardware. */
#define FOP(expr)                                                                          \
    do {                                                                                   \
        if (dp) {                                                                          \
            double a = c->vfp.df[n], b = c->vfp.df[m], x = c->vfp.df[d];                   \
            (void)a; (void)b; (void)x;                                                     \
            c->vfp.df[d] = (expr);                                                         \
        } else {                                                                           \
            float a = c->vfp.f[n], b = c->vfp.f[m], x = c->vfp.f[d];                       \
            (void)a; (void)b; (void)x;                                                     \
            c->vfp.f[d] = (float)(expr);                                                       \
        }                                                                                  \
    } while (0)
#define FFMA(fa, fb, fx) (dp ? fma((fa), (fb), (fx)) : fmaf((float)(fa), (float)(fb), (float)(fx)))

static a32_stop exec_vfp_dp(a32_cpu *c, uint32_t i)
{
    bool dp = (i >> 8) & 1, op6 = (i >> 6) & 1;
    uint32_t opc1 = ((i >> 21) & 4) | ((i >> 20) & 3);
    uint32_t d = dp ? vd_d(i) : vd_s(i), n = dp ? vn_d(i) : vn_s(i), m = dp ? vm_d(i) : vm_s(i);
    switch (opc1) {
    case 0: if (op6) FOP(x - a * b); else FOP(x + a * b); return A32_OK;
    case 1: if (op6) FOP(-x - a * b); else FOP(-x + a * b); return A32_OK;
    case 2: if (op6) FOP(-(a * b)); else FOP(a * b); return A32_OK;
    case 3: if (op6) FOP(a - b); else FOP(a + b); return A32_OK;
    case 4: if (op6) return A32_UNDEF; FOP(a / b); return A32_OK;
    case 5: if (op6) FOP(FFMA(-a, b, -x)); else FOP(FFMA(a, b, -x)); return A32_OK;
    case 6: if (op6) FOP(FFMA(-a, b, x)); else FOP(FFMA(a, b, x)); return A32_OK;
    default: break;
    }
    if (!op6) {   /* VMOV immediate */
        uint32_t imm = ((i >> 12) & 0xF0) | (i & 15), a7 = imm >> 7, b6 = (imm >> 6) & 1, cdefgh = imm & 0x3F;
        if (dp)
            c->vfp.d[d] = (uint64_t)a7 << 63 | (uint64_t)(b6 ^ 1) << 62 | (uint64_t)(b6 ? 0xFF : 0) << 54 | (uint64_t)cdefgh << 48;
        else
            c->vfp.s[d] = a7 << 31 | (b6 ^ 1) << 30 | (b6 ? 0x1Fu : 0) << 25 | cdefgh << 19;
        return A32_OK;
    }
    {
        uint32_t opc2 = (i >> 16) & 15;
        bool op7 = (i >> 7) & 1;
        switch (opc2) {
        case 0: if (op7) FOP(fabs(b)); else FOP(b); return A32_OK;
        case 1: if (op7) FOP(sqrt(b)); else FOP(-b); return A32_OK;
        case 4: fp_compare(c, dp ? c->vfp.df[d] : c->vfp.f[d], dp ? c->vfp.df[m] : c->vfp.f[m]); return A32_OK;
        case 5: fp_compare(c, dp ? c->vfp.df[d] : c->vfp.f[d], 0.0); return A32_OK;
        case 6: case 7:
            if (opc2 == 6 || !op7) {   /* VRINTR / VRINTZ (6), VRINTX (7, op7 = 0) */
                uint32_t mode = (opc2 == 6 && op7) ? 3 : (c->fpscr >> 22) & 3;
                if (dp) c->vfp.df[d] = round_mode(c->vfp.df[m], mode);
                else c->vfp.f[d] = (float)round_mode(c->vfp.f[m], mode);
                return A32_OK;
            }
            if (dp) c->vfp.f[vd_s(i)] = (float)c->vfp.df[m];
            else c->vfp.df[vd_d(i)] = (double)c->vfp.f[m];
            return A32_OK;
        case 8: {   /* integer (in Sm) to float */
            uint32_t v = c->vfp.s[vm_s(i)];
            double r = op7 ? (double)(int32_t)v : (double)v;
            if (dp) c->vfp.df[d] = r;
            else c->vfp.f[d] = (float)r;
            return A32_OK;
        }
        case 12: case 13: {   /* float to integer (in Sd) */
            double v = dp ? c->vfp.df[m] : c->vfp.f[m];
            c->vfp.s[vd_s(i)] = fp_to_int(v, opc2 & 1, op7 ? 3 : (c->fpscr >> 22) & 3);
            return A32_OK;
        }
        case 10: case 11: case 14: case 15: {   /* float <-> fixed point, in place */
            bool to_fixed = (opc2 >> 2) & 1, uns = opc2 & 1, sx = op7;
            uint32_t size = sx ? 32 : 16, imm = ((i & 15) << 1) | ((i >> 5) & 1);
            int frac = (int)size - (int)imm;
            double scale = ldexp(1.0, frac);
            if (to_fixed) {
                double v = (dp ? c->vfp.df[d] : c->vfp.f[d]) * scale;
                uint32_t r = fp_to_int(v, !uns, 3);
                if (size == 16) r = uns ? (v >= 65535.0 ? 0xFFFF : r & 0xFFFF) : (uint32_t)(uint16_t)(int16_t)(v >= 32767.0 ? 32767 : v <= -32768.0 ? -32768 : (int32_t)r);
                if (dp) c->vfp.d[d] = r; else c->vfp.s[d] = r;
            } else {
                uint32_t raw = dp ? (uint32_t)c->vfp.d[d] : c->vfp.s[d];
                double v;
                if (size == 16) v = uns ? (double)(raw & 0xFFFF) : (double)(int16_t)raw;
                else v = uns ? (double)raw : (double)(int32_t)raw;
                v /= scale;
                if (dp) c->vfp.df[d] = v; else c->vfp.f[d] = (float)v;
            }
            return A32_OK;
        }
        default:
            return A32_UNDEF;
        }
    }
}

/* VMOV between core and VFP registers, VMRS/VMSR, VDUP from a core register. */
static a32_stop exec_vfp_rt(a32_cpu *c, uint32_t i)
{
    uint32_t rt = (i >> 12) & 15;
    bool l = (i >> 20) & 1;
    if (!(i & 0x100)) {
        uint32_t opc = (i >> 21) & 7;
        if (opc == 0) {
            uint32_t n = vn_s(i);
            if (l) c->r[rt] = c->vfp.s[n];
            else c->vfp.s[n] = c->r[rt];
            return A32_OK;
        }
        if (opc == 7) {
            uint32_t reg = (i >> 16) & 15, v;
            if (!l) {
                if (reg == 1) set_fpscr(c, c->r[rt]);
                return A32_OK;   /* FPEXC and the ID registers can't be written in user mode */
            }
            switch (reg) {
            case 0: v = 0x41034070; break;          /* FPSID */
            case 1: v = get_fpscr(c); break;
            case 6: v = 0x11000011; break;          /* MVFR1: FP16 conversions, NEON */
            case 7: v = 0x10110222; break;          /* MVFR0 */
            case 8: v = 0x40000000; break;          /* FPEXC.EN */
            default: return A32_UNDEF;
            }
            if (rt == 15) { c->n = c->fn; c->z = c->fz; c->c = c->fc; c->v = c->fv; }
            else c->r[rt] = v;
            return A32_OK;
        }
        return A32_UNDEF;
    }
    {
        uint32_t dreg = ((i >> 3) & 0x10) | ((i >> 16) & 15);
        uint32_t opc1 = (i >> 21) & 3, opc2 = (i >> 5) & 3, size, idx;
        if (!l && (i & (1u << 23))) {   /* VDUP (core) */
            bool b = (i >> 22) & 1, e = (i >> 5) & 1, q = (i >> 21) & 1;
            uint32_t v = c->r[rt];
            uint64_t pat;
            if (b) pat = 0x0101010101010101ull * (v & 0xFF);
            else if (e) pat = 0x0001000100010001ull * (v & 0xFFFF);
            else pat = (uint64_t)v << 32 | v;
            if (q && (dreg & 1)) return A32_UNDEF;
            c->vfp.d[dreg] = pat;
            if (q) c->vfp.d[dreg + 1] = pat;
            return A32_OK;
        }
        if (opc1 & 2) { size = 8; idx = ((opc1 & 1) << 2) | opc2; }
        else if (opc2 & 1) { size = 16; idx = ((opc1 & 1) << 1) | (opc2 >> 1); }
        else if (opc2 == 0) { size = 32; idx = opc1 & 1; }
        else return A32_UNDEF;
        {
            uint64_t lane = size == 32 ? 0xFFFFFFFFull : ((1ull << size) - 1);
            unsigned sh = idx * size;
            if (!l) {
                c->vfp.d[dreg] = (c->vfp.d[dreg] & ~(lane << sh)) | (((uint64_t)c->r[rt] & lane) << sh);
            } else {
                uint32_t v = (uint32_t)((c->vfp.d[dreg] >> sh) & lane);
                if (!(i & (1u << 23)) && size < 32)
                    v = size == 8 ? (uint32_t)(int32_t)(int8_t)v : (uint32_t)(int32_t)(int16_t)v;
                c->r[rt] = v;
            }
        }
        return A32_OK;
    }
}

/* VLDR VSTR VLDM VSTM VPUSH VPOP, VMOV to/from two core registers, MRRC (counter) */
static a32_stop exec_cp_ls(a32_cpu *c, uint32_t i)
{
    uint32_t cp = (i >> 8) & 15;
    if ((i & 0x0FE00000) == 0x0C400000) {   /* MCRR / MRRC */
        uint32_t rt = (i >> 12) & 15, rt2 = (i >> 16) & 15;
        bool l = (i >> 20) & 1;
        if (cp == 15) {
            if (l && (i & 15) == 14 && ((i >> 4) & 15) <= 1) {
                uint64_t t = c->ticks ? c->ticks() : 0;
                c->r[rt] = (uint32_t)t;
                c->r[rt2] = (uint32_t)(t >> 32);
                return A32_OK;
            }
            return A32_UNDEF;
        }
        if ((cp & 14) != 10) return A32_UNDEF;
        if (i & 0x100) {   /* one double */
            uint32_t m = vm_d(i);
            if (l) { c->r[rt] = (uint32_t)c->vfp.d[m]; c->r[rt2] = (uint32_t)(c->vfp.d[m] >> 32); }
            else c->vfp.d[m] = (uint64_t)c->r[rt2] << 32 | c->r[rt];
        } else {           /* two singles */
            uint32_t m = vm_s(i);
            if (m == 63) return A32_UNDEF;
            if (l) { c->r[rt] = c->vfp.s[m]; c->r[rt2] = c->vfp.s[m + 1]; }
            else { c->vfp.s[m] = c->r[rt]; c->vfp.s[m + 1] = c->r[rt2]; }
        }
        return A32_OK;
    }
    if ((cp & 14) != 10)
        return A32_UNDEF;
    {
        bool p = (i >> 24) & 1, u = (i >> 23) & 1, w = (i >> 21) & 1, l = (i >> 20) & 1, dp = cp & 1;
        uint32_t rn = (i >> 16) & 15, imm8 = i & 0xFF;
        uint32_t base = rn == 15 ? (c->r[15] & ~3u) : c->r[rn];
        if (p && !w) {   /* VLDR / VSTR */
            uint32_t a = u ? base + imm8 * 4 : base - imm8 * 4;
            void *reg = dp ? (void *)&c->vfp.d[vd_d(i)] : (void *)&c->vfp.s[vd_s(i)];
            if (l ? !ld(c, a, reg, dp ? 8 : 4) : !st(c, a, reg, dp ? 8 : 4))
                return A32_FAULT;
            return A32_OK;
        }
        if (p == u)
            return A32_UNDEF;
        {
            uint32_t bytes = imm8 * 4, a = u ? base : base - bytes;
            uint32_t count = dp ? imm8 / 2 : imm8, first = dp ? vd_d(i) : vd_s(i);
            if (first + count > (dp ? 32u : 64u) || count == 0)
                return A32_UNDEF;
            if (dp) {
                if (l ? !ld(c, a, &c->vfp.d[first], count * 8) : !st(c, a, &c->vfp.d[first], count * 8))
                    return A32_FAULT;
            } else {
                if (l ? !ld(c, a, &c->vfp.s[first], count * 4) : !st(c, a, &c->vfp.s[first], count * 4))
                    return A32_FAULT;
            }
            if (w)
                c->r[rn] = u ? base + bytes : base - bytes;
        }
        return A32_OK;
    }
}

/* Coprocessor data operations and register transfers: VFP, and the CP15 thread registers. */
static a32_stop exec_cp(a32_cpu *c, uint32_t i)
{
    uint32_t cp = (i >> 8) & 15;
    if ((cp & 14) == 10)
        return (i & 0x10) ? exec_vfp_rt(c, i) : exec_vfp_dp(c, i);
    if (cp == 15 && (i & 0x10)) {
        uint32_t opc1 = (i >> 21) & 7, crn = (i >> 16) & 15, rt = (i >> 12) & 15, crm = i & 15, opc2 = (i >> 5) & 7;
        bool l = (i >> 20) & 1;
        if (crn == 13 && opc1 == 0 && crm == 0 && (opc2 == 2 || opc2 == 3)) {
            uint32_t *reg = opc2 == 2 ? &c->tpidrurw : &c->tpidruro;
            if (l) c->r[rt] = *reg;
            else if (opc2 == 2) *reg = c->r[rt];
            else return A32_UNDEF;
            return A32_OK;
        }
        if (crn == 14 && opc1 == 0 && crm == 0 && opc2 == 0 && l) {   /* CNTFRQ */
            c->r[rt] = 19200000;
            return A32_OK;
        }
        if (crn == 7 && opc1 == 0 && !l && ((crm == 10 && (opc2 == 4 || opc2 == 5)) || (crm == 5 && opc2 == 4))) {
            fence();   /* CP15 barriers (old-style DSB / DMB / ISB) */
            return A32_OK;
        }
    }
    return A32_UNDEF;
}

a32_stop a32_exec_neon(a32_cpu *c, uint32_t i);

/* Rounding for VRINTA/N/P/M and VCVTA/N/P/M: rm 0 = nearest, ties away; 1 = nearest even; 2 = +inf; 3 = -inf. */
static double round_rm(double v, uint32_t rm)
{
    switch (rm) {
    case 0: return round(v);
    case 1: return nearbyint(v);
    case 2: return ceil(v);
    default: return floor(v);
    }
}

double a32_round_rm(double v, uint32_t rm) { return round_rm(v, rm); }

/* ARMv8 VFP additions with cond = 1111: VSEL, VMAXNM, VMINNM, VRINTA/N/P/M, VCVTA/N/P/M. */
static a32_stop exec_vfp_v8(a32_cpu *c, uint32_t i)
{
    bool dp = (i >> 8) & 1;
    uint32_t d = dp ? vd_d(i) : vd_s(i), n = dp ? vn_d(i) : vn_s(i), m = dp ? vm_d(i) : vm_s(i);
    if (!(i & (1u << 23))) {   /* VSEL: GE / GT / EQ / VS on the APSR flags */
        bool take;
        if (i & 0x40) return A32_UNDEF;
        switch ((i >> 20) & 3) {
        case 0: take = c->z; break;
        case 1: take = c->v; break;
        case 2: take = c->n == c->v; break;
        default: take = !c->z && c->n == c->v; break;
        }
        if (dp) c->vfp.d[d] = c->vfp.d[take ? n : m];
        else c->vfp.s[d] = c->vfp.s[take ? n : m];
        return A32_OK;
    }
    if ((i & 0x00B00000) == 0x00800000) {   /* VMAXNM / VMINNM: a quiet NaN loses to a number */
        bool min = (i >> 6) & 1;
        if (dp) c->vfp.df[d] = min ? fmin(c->vfp.df[n], c->vfp.df[m]) : fmax(c->vfp.df[n], c->vfp.df[m]);
        else c->vfp.f[d] = min ? fminf(c->vfp.f[n], c->vfp.f[m]) : fmaxf(c->vfp.f[n], c->vfp.f[m]);
        return A32_OK;
    }
    if ((i & 0x00BC0040) == 0x00B80040) {   /* VRINTA/N/P/M */
        uint32_t rm = (i >> 16) & 3;
        if (dp) c->vfp.df[d] = round_rm(c->vfp.df[m], rm);
        else c->vfp.f[d] = (float)round_rm(c->vfp.f[m], rm);
        return A32_OK;
    }
    if ((i & 0x00BC0040) == 0x00BC0040) {   /* VCVTA/N/P/M to integer (result in Sd) */
        uint32_t rm = (i >> 16) & 3;
        double v = dp ? c->vfp.df[m] : c->vfp.f[m];
        c->vfp.s[vd_s(i)] = fp_to_int(isnan(v) ? v : round_rm(v, rm), (i >> 7) & 1, 3);
        return A32_OK;
    }
    return A32_UNDEF;
}

/* cond == 1111 */
static a32_stop exec_uncond(a32_cpu *c, uint32_t i)
{
    if ((i & 0x0E000000) == 0x0A000000) {   /* BLX immediate: switches to Thumb */
        int32_t off = ((int32_t)(i << 8)) >> 6;
        c->r[14] = c->pc;
        c->pc = c->r[15] + (uint32_t)off + ((i >> 23) & 2);
        c->thumb = true;
        return A32_OK;
    }
    if ((i & 0xFFFFFF00) == 0xF57FF000) {
        uint32_t op = (i >> 4) & 15;
        if (op == 1) { c->excl_valid = false; return A32_OK; }   /* CLREX */
        if (op >= 4 && op <= 6) { fence(); return A32_OK; }        /* DSB DMB ISB */
        return A32_UNDEF;
    }
    if ((i & 0xFF30F000) == 0xF510F000 || (i & 0xFF30F010) == 0xF710F000 ||
        (i & 0xFF70F000) == 0xF450F000 || (i & 0xFF70F010) == 0xF650F000)
        return A32_OK;   /* PLD PLDW PLI */
    if ((i & 0xFF000E10) == 0xFE000A00)
        return exec_vfp_v8(c, i);
    if ((i & 0xFE000000) == 0xF2000000 || (i & 0xFF100000) == 0xF4000000)
        return a32_exec_neon(c, i);
    return A32_UNDEF;
}

static a32_stop exec_arm(a32_cpu *c, uint32_t i)
{
    uint32_t cond = i >> 28;
    if (cond == 0xF)
        return exec_uncond(c, i);
    if (!cond_pass(c, cond))
        return A32_OK;
    switch ((i >> 25) & 7) {
    case 0:
        if ((i & 0x90) == 0x90) {
            if ((i & 0x60) == 0)
                return (i & (1u << 24)) ? exec_sync(c, i) : exec_mul(c, i);
            return exec_extra_ls(c, i);
        }
        if ((i & 0x01900000) == 0x01000000)
            return exec_misc(c, i);
        return exec_dp(c, i, false);
    case 1:
        if ((i & 0x01900000) == 0x01000000) {
            uint32_t op = (i >> 20) & 0x1F, rd = (i >> 12) & 15, imm16 = ((i >> 4) & 0xF000) | (i & 0xFFF);
            if (op == 0x10) { c->r[rd] = imm16; return A32_OK; }                                   /* MOVW */
            if (op == 0x14) { c->r[rd] = (c->r[rd] & 0xFFFF) | imm16 << 16; return A32_OK; }       /* MOVT */
            if ((i & 0x0FFFFF00) == 0x0320F000) return A32_OK;                                     /* NOP YIELD WFE WFI SEV */
            if (op == 0x12) { msr_flags(c, (i >> 16) & 15, ror32(i & 0xFF, (i >> 7) & 0x1E)); return A32_OK; }
            return A32_UNDEF;
        }
        return exec_dp(c, i, true);
    case 2:
        return exec_ls(c, i, false);
    case 3:
        if (i & 0x10)
            return exec_media(c, i);
        return exec_ls(c, i, true);
    case 4:
        return exec_ldm(c, i);
    case 5: {
        int32_t off = ((int32_t)(i << 8)) >> 6;
        if (i & (1u << 24))
            c->r[14] = c->pc;
        c->pc = c->r[15] + (uint32_t)off;
        return A32_OK;
    }
    case 6:
        return exec_cp_ls(c, i);
    default:
        if (i & (1u << 24)) {
            c->svc_imm = i & 0xFFFFFF;
            return A32_SVC;
        }
        return exec_cp(c, i);
    }
}

a32_native_fn (*a32_native_lookup)(uint32_t pc);
void (*a32_uncompiled_hook)(uint32_t pc);
uint32_t a32_game_lo, a32_game_hi;

a32_stop a32_exec(a32_cpu *c, uint32_t ins) { return exec_arm(c, ins); }

bool a32_exact_slices;

static bool budget_left(const a32_cpu *c)
{
    if (!a32_exact_slices) return c->steps < c->steps_end;
    return !(c->at_check && c->steps >= c->steps_end) && c->steps < c->steps_end + A32_SLICE_CAP;
}

/* The loop of a32_run and a32_call: native code where there is some, else the interpreter, until
   the budget is used up, something stops the CPU or (until_ret) the code returns to ret. */
static a32_stop run(a32_cpu *c, uint32_t ret, bool until_ret)
{
    /* the native code just handed over: where it went is worth compiling. A nested call (until_ret)
       starts at a function, often a leaf without a PUSH reached through a register: note it too */
    bool from_native = until_ret;
    /* at_check is kept on entry: a nested run that resumes after recompiled code stopped at a check
       point (a direct C call whose callee used up the budget) must stop at once too */
    while (budget_left(c)) {
        uint32_t pc = c->pc, ins;
        c->at_check = false;
        if (until_ret && pc == ret && !c->thumb)
            return A32_OK;
        a32_stop s;
        a32_native_fn fn;
        if (!c->thumb && a32_native_lookup && (fn = a32_native_lookup(pc)) != NULL) {
            /* recompiled code: it keeps steps, pc and the stop details as below */
            uint64_t before = c->steps;
            s = fn(c);
            if (s != A32_OK) return s;
            if (c->halt) {
                c->r[15] = c->pc;
                return A32_HALT;
            }
            if (c->steps != before || c->pc != pc) {
                from_native = true;
                continue;
            }
            /* it ran nothing (it doesn't cover this address after all): interpret the instruction */
        }
        if (c->thumb) {
            c->stop_insn = mem_ok(pc, 2, MEM_X) ? (uint32_t)(mem_rd32(pc) & 0xFFFF) : 0;
            c->r[15] = pc;
            return A32_UNDEF;   /* Thumb isn't interpreted yet */
        }
        if (!mem_ok(pc, 4, MEM_X)) {
            c->fault_addr = pc;
            c->stop_insn = 0;
            c->r[15] = pc;
            return A32_FAULT;
        }
        ins = mem_rd32(pc);
        if (a32_uncompiled_hook && (from_native || (ins & 0xFFFF4000) == 0xE92D4000))
            a32_uncompiled_hook(pc);
        from_native = false;
        if (c->hist)
            c->hist[c->hist_pos++ % A32_HIST] = pc;
        c->r[15] = pc + 8;
        c->pc = pc + 4;
        s = exec_arm(c, ins);
        if (s != A32_OK) {
            c->stop_insn = ins;
            if (s == A32_SVC) {
                c->steps++;
                if (pc - a32_game_lo < a32_game_hi - a32_game_lo) c->interp_steps++;
                else c->other_steps++;
            } else c->pc = pc;
            c->r[15] = c->pc;
            return s;
        }
        c->steps++;
        if (pc - a32_game_lo < a32_game_hi - a32_game_lo) c->interp_steps++;
        else c->other_steps++;
        /* a taken backward B/Bcc: where recompiled code checks the budget */
        if ((ins & 0x0F000000u) == 0x0A000000u && ins < 0xF0000000u && c->pc != pc + 4 && c->pc <= pc) c->at_check = true;
        if (c->halt) {
            c->r[15] = c->pc;
            return A32_HALT;
        }
    }
    c->r[15] = c->pc;
    return A32_OK;
}

a32_stop a32_run(a32_cpu *c, uint64_t max_steps)
{
    c->steps_end = c->steps + max_steps;
    return run(c, 0, false);
}

a32_stop a32_call(a32_cpu *c, uint32_t ret) { return run(c, ret, true); }

const char *a32_stop_name(a32_stop s)
{
    static const char *names[] = {"ok", "svc", "undefined instruction", "memory fault", "breakpoint", "halted"};
    return (unsigned)s < sizeof names / sizeof *names ? names[s] : "?";
}
