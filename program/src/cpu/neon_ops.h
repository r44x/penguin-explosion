/* NEON (Advanced SIMD) element operations, shared by the interpreter (a32_neon.c) and the
   recompiled code (built by penguin-tcc), so both give the same results bit for bit. One call is one
   element (lane) of one operation; decoding, and which encodings are undefined, stay with the caller.
   No C library: whoever includes this defines first
     NEON_FMAF(x, y, z)       fused multiply-add (fmaf)
     NEON_MINMAXF(x, y, min)  fminf when min, else fmaxf
     NEON_SQRTF(x)            sqrtf
   Floats are handled as their bits where C compilers could differ (negation, absolute value, NaN
   tests), a NaN result is the default NaN (as NEON's, whatever the C compiler kept), and every float operation goes through a float variable (TinyCC keeps more precision in
   expressions otherwise). */
#ifndef PEN_CPU_NEON_OPS_H
#define PEN_CPU_NEON_OPS_H

#ifdef PEN_GENERATED
#include "a32.h"
#else
#include "cpu/a32.h"
#endif

#define NEON_QC (1u << 27)   /* FPSCR cumulative saturation */
#define NEON_I64_MAX 0x7FFFFFFFFFFFFFFFLL
#define NEON_I64_MIN (-NEON_I64_MAX - 1)

static inline uint64_t neon_mask(int esz) { return esz == 64 ? ~0ull : (1ull << esz) - 1; }
static inline int64_t neon_sx(uint64_t v, int esz) { return esz == 64 ? (int64_t)v : (int64_t)(v << (64 - esz)) >> (64 - esz); }
static inline float neon_f32(uint64_t b) { union { uint32_t u; float f; } x; x.u = (uint32_t)b; return x.f; }
static inline uint32_t neon_bits(float f) { union { uint32_t u; float f; } x; x.f = f; return x.u; }
static inline bool neon_isnan(uint32_t b) { return (b & 0x7FFFFFFFu) > 0x7F800000u; }
static inline float neon_neg(float f) { return neon_f32(neon_bits(f) ^ 0x80000000u); }
static inline float neon_abs(float f) { return neon_f32(neon_bits(f) & 0x7FFFFFFFu); }
#define NEON_DEFAULT_NAN 0x7FC00000u   /* NEON always uses the default NaN */
static inline uint32_t neon_dn(float f) { uint32_t b = neon_bits(f); return neon_isnan(b) ? NEON_DEFAULT_NAN : b; }

/* Signed / unsigned saturation to esz bits (QC set when it saturates). */
static inline uint64_t neon_sat_s(a32_cpu *c, int64_t v, int esz)
{
    int64_t hi = esz == 64 ? NEON_I64_MAX : ((int64_t)1 << (esz - 1)) - 1, lo = -hi - 1;
    if (v > hi) { c->fpscr |= NEON_QC; return (uint64_t)hi & neon_mask(esz); }
    if (v < lo) { c->fpscr |= NEON_QC; return (uint64_t)lo & neon_mask(esz); }
    return (uint64_t)v & neon_mask(esz);
}

static inline uint64_t neon_sat_u(a32_cpu *c, int64_t v, int esz)
{
    uint64_t hi = neon_mask(esz);
    if (v < 0) { c->fpscr |= NEON_QC; return 0; }
    if (esz < 64 && (uint64_t)v > hi) { c->fpscr |= NEON_QC; return hi; }
    return (uint64_t)v;
}

/* 64-bit saturating add / subtract */
static inline uint64_t neon_qadd64(a32_cpu *c, uint64_t a, uint64_t b, bool uns, bool sub)
{
    if (uns) {
        if (sub) { if (b > a) { c->fpscr |= NEON_QC; return 0; } return a - b; }
        if (a + b < a) { c->fpscr |= NEON_QC; return ~0ull; }
        return a + b;
    } else {
        int64_t x = (int64_t)a, y = (int64_t)b, r;
        if (sub) {
            if ((y > 0 && x < NEON_I64_MIN + y) || (y < 0 && x > NEON_I64_MAX + y)) { c->fpscr |= NEON_QC; return x < 0 ? (uint64_t)NEON_I64_MIN : (uint64_t)NEON_I64_MAX; }
            r = x - y;
        } else {
            if ((y > 0 && x > NEON_I64_MAX - y) || (y < 0 && x < NEON_I64_MIN - y)) { c->fpscr |= NEON_QC; return x < 0 ? (uint64_t)NEON_I64_MIN : (uint64_t)NEON_I64_MAX; }
            r = x + y;
        }
        return (uint64_t)r;
    }
}

/* Shift by a signed amount (VSHL/VRSHL/VQSHL/VQRSHL by register, VQSHL by immediate). */
static inline uint64_t neon_shift(a32_cpu *c, uint64_t v, int8_t sh, int esz, bool uns, bool round, bool sat)
{
    if (sh >= 0) {
        if (!sat) return sh >= esz ? 0 : (v << sh) & neon_mask(esz);
        if (uns) {
            if (sh >= esz) { if (!v) return 0; c->fpscr |= NEON_QC; return neon_mask(esz); }
            if ((v << sh) >> sh != v || ((v << sh) & ~neon_mask(esz))) { c->fpscr |= NEON_QC; return neon_mask(esz); }
            return (v << sh) & neon_mask(esz);
        } else {
            int64_t s = neon_sx(v, esz), r;
            if (sh >= esz) return s ? neon_sat_s(c, s < 0 ? NEON_I64_MIN : NEON_I64_MAX, esz) : 0;
            r = (int64_t)((uint64_t)s << sh);
            if (r >> sh != s) return neon_sat_s(c, s < 0 ? NEON_I64_MIN : NEON_I64_MAX, esz);
            return neon_sat_s(c, r, esz);
        }
    }
    {
        int n = -sh;
        if (uns) {
            uint64_t r = n >= 64 ? 0 : v >> n;
            if (round && n <= 64 && n > 0) r += (v >> (n - 1)) & 1;
            return r & neon_mask(esz);
        } else {
            int64_t s = neon_sx(v, esz), r = n >= 64 ? (s < 0 ? -1 : 0) : s >> n;
            if (round && n <= 64 && n > 0) r += (s >> (n - 1)) & 1;
            return (uint64_t)r & neon_mask(esz);
        }
    }
}

static inline uint64_t neon_pmul8(uint64_t x, uint64_t y)   /* polynomial (carry-less) 8 x 8 */
{
    uint64_t p = 0;
    for (int bit = 0; bit < 8; bit++) if (y >> bit & 1) p ^= x << bit;
    return p;
}

/* VQDMULH / VQRDMULH (round) on one element */
static inline uint64_t neon_qdmulh(a32_cpu *c, int64_t x, int64_t y, int esz, bool round)
{
    int64_t p = 2 * x * y + (round ? (int64_t)1 << (esz - 1) : 0);
    if (x == y && x == -((int64_t)1 << (esz - 1))) { c->fpscr |= NEON_QC; return neon_mask(esz) >> 1; }
    return (uint64_t)(p >> esz);
}

/* ---- three registers of the same length ---- */

/* integer: key is A << 1 | B (bits 11:8 and 4) */
static inline bool neon_int3_ok(uint32_t key, uint32_t u, int esz)
{
    if (key == 19) return !u || esz == 8;
    if (key == 22) return esz != 8 && esz != 64;
    return key <= 18 && key != 3;
}

static inline uint64_t neon_int3(a32_cpu *c, uint32_t key, uint32_t u, int esz, uint64_t x, uint64_t y, uint64_t z)
{
    int64_t sxv = neon_sx(x, esz), syv = neon_sx(y, esz);
    switch (key) {
    case 0: return u ? (x + y) >> 1 : (uint64_t)((sxv + syv) >> 1);                                   /* VHADD */
    case 1: return esz == 64 ? neon_qadd64(c, x, y, u, false) : u ? neon_sat_u(c, (int64_t)(x + y), esz) : neon_sat_s(c, sxv + syv, esz);
    case 2: return u ? (x + y + 1) >> 1 : (uint64_t)((sxv + syv + 1) >> 1);                           /* VRHADD */
    case 4: return u ? (uint64_t)((int64_t)x - (int64_t)y) >> 1 : (uint64_t)((sxv - syv) >> 1);       /* VHSUB */
    case 5: return esz == 64 ? neon_qadd64(c, x, y, u, true) : u ? neon_sat_u(c, (int64_t)x - (int64_t)y, esz) : neon_sat_s(c, sxv - syv, esz);
    case 6: return (u ? x > y : sxv > syv) ? neon_mask(esz) : 0;                                      /* VCGT */
    case 7: return (u ? x >= y : sxv >= syv) ? neon_mask(esz) : 0;                                    /* VCGE */
    case 8: return neon_shift(c, y, (int8_t)x, esz, u, false, false);                                 /* VSHL */
    case 9: return neon_shift(c, y, (int8_t)x, esz, u, false, true);                                  /* VQSHL */
    case 10: return neon_shift(c, y, (int8_t)x, esz, u, true, false);                                 /* VRSHL */
    case 11: return neon_shift(c, y, (int8_t)x, esz, u, true, true);                                  /* VQRSHL */
    case 12: return u ? (x > y ? x : y) : (sxv > syv ? x : y);                                        /* VMAX */
    case 13: return u ? (x < y ? x : y) : (sxv < syv ? x : y);                                        /* VMIN */
    case 14: return u ? (x > y ? x - y : y - x) : (uint64_t)(sxv > syv ? sxv - syv : syv - sxv);      /* VABD */
    case 15: return z + (u ? (x > y ? x - y : y - x) : (uint64_t)(sxv > syv ? sxv - syv : syv - sxv));   /* VABA */
    case 16: return u ? x - y : x + y;                                                                /* VADD VSUB */
    case 17: return u ? (x == y ? neon_mask(esz) : 0) : ((x & y) ? neon_mask(esz) : 0);               /* VCEQ VTST */
    case 18: return u ? z - x * y : z + x * y;                                                        /* VMLA VMLS */
    case 19: return u ? neon_pmul8(x, y) : x * y;                                                     /* VMUL (.P8) */
    default: return neon_qdmulh(c, sxv, syv, esz, u);                                                 /* VQDMULH VQRDMULH */
    }
}

/* logic: key is U << 2 | size */
static inline uint64_t neon_logic(uint32_t key, uint64_t x, uint64_t y, uint64_t z)
{
    switch (key) {
    case 0: return x & y;
    case 1: return x & ~y;
    case 2: return x | y;
    case 3: return x | ~y;
    case 4: return x ^ y;
    case 5: return (z & x) | (~z & y);    /* VBSL */
    case 6: return (y & x) | (~y & z);    /* VBIT */
    default: return (~y & x) | (y & z);   /* VBIF */
    }
}

/* float: key is A << 4 | B << 3 | U << 2 | size bit 1 */
static inline bool neon_f3_ok(uint32_t key)
{
    switch (key) {
    case 0xC8: case 0xC9: case 0xD0: case 0xD1: case 0xD5: case 0xD8: case 0xD9: case 0xDC: case 0xE0: case 0xE4:
    case 0xE5: case 0xEC: case 0xED: case 0xF0: case 0xF1: case 0xF8: case 0xF9: return true;
    default: return false;
    }
}

static inline uint32_t neon_f3(uint32_t key, uint64_t xb, uint64_t yb, uint64_t zb)
{
    float x = neon_f32(xb), y = neon_f32(yb), z = neon_f32(zb), p, o;
    switch (key) {
    case 0xC8: o = NEON_FMAF(x, y, z); break;                       /* VFMA */
    case 0xC9: o = NEON_FMAF(neon_neg(x), y, z); break;             /* VFMS */
    case 0xD0: o = x + y; break;
    case 0xD1: o = x - y; break;
    case 0xD5: p = x - y; o = neon_abs(p); break;                   /* VABD */
    case 0xD8: p = x * y; o = z + p; break;                         /* VMLA */
    case 0xD9: p = x * y; o = z - p; break;                         /* VMLS */
    case 0xDC: o = x * y; break;                                    /* VMUL */
    case 0xE0: return x == y ? ~0u : 0;                             /* VCEQ */
    case 0xE4: return x >= y ? ~0u : 0;                             /* VCGE */
    case 0xE5: return x > y ? ~0u : 0;                              /* VCGT */
    case 0xEC: p = neon_abs(x); o = neon_abs(y); return p >= o ? ~0u : 0;   /* VACGE */
    case 0xED: p = neon_abs(x); o = neon_abs(y); return p > o ? ~0u : 0;    /* VACGT */
    case 0xF0: if (neon_isnan((uint32_t)xb) || neon_isnan((uint32_t)yb)) return NEON_DEFAULT_NAN; o = NEON_MINMAXF(x, y, 0); break;
    case 0xF1: if (neon_isnan((uint32_t)xb) || neon_isnan((uint32_t)yb)) return NEON_DEFAULT_NAN; o = NEON_MINMAXF(x, y, 1); break;
    case 0xF8: p = x * y; o = 2.0f - p; break;                      /* VRECPS */
    default: p = x * y; p = 3.0f - p; o = p / 2.0f; break;          /* VRSQRTS */
    }
    return neon_dn(o);
}

/* VPADD.F32 (a 13), VPMAX.F32 / VPMIN.F32 (op 0 / 1) on a pair */
static inline uint32_t neon_fpair(uint32_t a, uint32_t op, uint64_t xb, uint64_t yb)
{
    float x = neon_f32(xb), y = neon_f32(yb), o;
    if (a == 13) o = x + y;
    else o = NEON_MINMAXF(x, y, op);
    return neon_dn(o);
}

/* VPADD (a 11), VPMAX / VPMIN (a 10, b 0 / 1) on an integer pair */
static inline uint64_t neon_ipair(uint32_t a, uint32_t b, uint32_t u, int esz, uint64_t x, uint64_t y)
{
    if (a == 11) return x + y;
    if (u) return b ? (x < y ? x : y) : (x > y ? x : y);
    return b ? (neon_sx(x, esz) < neon_sx(y, esz) ? x : y) : (neon_sx(x, esz) > neon_sx(y, esz) ? x : y);
}

/* ---- two registers and a shift amount ---- */

static inline bool neon_shimm_ok(uint32_t a, uint32_t u) { return a <= 7 && ((a != 4 && a != 6) || u); }

/* VSHR VSRA VRSHR VRSRA VSRI VSHL VSLI VQSHLU VQSHL (immediate), A 0-7 */
static inline uint64_t neon_shimm(a32_cpu *c, uint32_t a, uint32_t u, int esz, int left, int right, uint64_t x, uint64_t z)
{
    switch (a) {
    case 0: case 1: case 2: case 3: {
        uint64_t s = u ? (right >= 64 ? 0 : x >> right) : (uint64_t)(right >= 64 ? (neon_sx(x, esz) < 0 ? -1 : 0) : neon_sx(x, esz) >> right);
        if (a & 2) s += right >= 65 ? 0 : (u ? (x >> (right - 1)) & 1 : ((uint64_t)neon_sx(x, esz) >> (right - 1)) & 1);
        return (a & 1) ? z + s : s;
    }
    case 4: {   /* VSRI */
        uint64_t mk = right >= 64 ? 0 : neon_mask(esz) >> right;
        return (z & ~mk) | ((right >= 64 ? 0 : x >> right) & mk);
    }
    case 5:   /* VSHL / VSLI */
        if (!u) return x << left;
        {
            uint64_t mk = (neon_mask(esz) << left) & neon_mask(esz);
            return (z & ~mk) | ((x << left) & mk);
        }
    case 6: {   /* VQSHLU: signed in, unsigned out */
        int64_t v = neon_sx(x, esz);
        if (v < 0) { c->fpscr |= NEON_QC; return 0; }
        return neon_shift(c, (uint64_t)v, (int8_t)left, esz, true, false, true);
    }
    default: return neon_shift(c, x, (int8_t)left, esz, u, false, true);   /* VQSHL */
    }
}

/* VSHRN VRSHRN VQSHRN VQRSHRN VQSHRUN VQRSHRUN (A 8, 9): one wide element to a narrow one */
static inline uint64_t neon_shrn(a32_cpu *c, uint32_t a, uint32_t u, uint32_t round, int esz, int sh, uint64_t x)
{
    bool sat = a == 9 || (a == 8 && u), to_uns = a == 8 && u, signed_in = (a == 9 && !u) || to_uns;
    if (signed_in) {
        int64_t v = neon_sx(x, esz * 2);
        v = round ? (v + ((int64_t)1 << (sh - 1))) >> sh : v >> sh;
        return sat ? (to_uns ? neon_sat_u(c, v, esz) : neon_sat_s(c, v, esz)) : (uint64_t)v & neon_mask(esz);
    } else {
        uint64_t v = round ? (x + (1ull << (sh - 1))) >> sh : x >> sh;
        return sat ? neon_sat_u(c, (int64_t)v, esz) : v & neon_mask(esz);
    }
}

/* VCVT between float and fixed point with frac fraction bits (1 to 32) */
static inline uint32_t neon_cvt_fixed(uint32_t u, bool to_fixed, int frac, uint32_t x)
{
    union { uint64_t u; double d; } p;
    p.u = (uint64_t)(1023 + frac) << 52;   /* 2^frac */
    if (to_fixed) {
        double v = (double)neon_f32(x);
        if (neon_isnan(x)) return 0;
        v = v * p.d;
        if (u) return v <= 0 ? 0 : v >= 4294967295.0 ? 0xFFFFFFFFu : (uint32_t)v;
        return v <= -2147483648.0 ? 0x80000000u : v >= 2147483647.0 ? 0x7FFFFFFFu : (uint32_t)(int32_t)v;
    } else {
        double v = u ? (double)x : (double)(int32_t)x;
        float f;
        v = v / p.d;
        f = (float)v;
        return neon_bits(f);
    }
}

/* ---- three registers of different lengths, two registers and a scalar ---- */

/* VMLA VMLS VMUL VQDMULH VQRDMULH by a scalar (A 0 1 4 5 8 9 12 13) */
static inline bool neon_scal_ok(uint32_t a, int esz)
{
    if (a == 1 || a == 5 || a == 9) return esz == 32;
    return a == 0 || a == 4 || a == 8 || a == 12 || a == 13;
}

static inline uint64_t neon_scal(a32_cpu *c, uint32_t a, int esz, uint64_t x, uint64_t s, uint64_t z)
{
    switch (a) {
    case 0: return z + x * s;
    case 4: return z - x * s;
    case 8: return x * s;
    case 12: case 13: return neon_qdmulh(c, neon_sx(x, esz), neon_sx(s, esz), esz, a == 13);
    default: {
        float xf = neon_f32(x), sf = neon_f32(s), zf = neon_f32(z), p = xf * sf, rf;
        rf = a == 1 ? zf + p : a == 5 ? zf - p : p;
        return neon_dn(rf);
    }
    }
}

/* VMLAL VMLSL VMULL VQDMLAL VQDMLSL VQDMULL by a scalar (A 2 6 10 3 7 11): x and s are narrow, acc wide */
static inline uint64_t neon_scal_long(a32_cpu *c, uint32_t a, uint32_t u, int esz, uint64_t x, uint64_t s, uint64_t acc)
{
    int wide = esz * 2;
    int64_t p = (u && (a == 2 || a == 6 || a == 10)) ? (int64_t)(x * s) : neon_sx(x, esz) * neon_sx(s, esz);
    switch (a) {
    case 2: return acc + (uint64_t)p;
    case 6: return acc - (uint64_t)p;
    case 10: return (uint64_t)p;
    case 3: return esz == 32 ? neon_qadd64(c, acc, neon_sat_s(c, 2 * p, 64), false, false) : neon_sat_s(c, neon_sx(acc, wide) + 2 * p, wide);
    case 7: return esz == 32 ? neon_qadd64(c, acc, neon_sat_s(c, 2 * p, 64), false, true) : neon_sat_s(c, neon_sx(acc, wide) - 2 * p, wide);
    default: return neon_sat_s(c, 2 * p, wide);
    }
}

/* three registers of different lengths (A 0-3, 5, 7-14; not 4 and 6): x is wide for A 1 and 3 */
static inline bool neon_long3_ok(uint32_t a, int esz) { return a != 4 && a != 6 && a <= 14 && (a != 14 || esz == 8); }

static inline uint64_t neon_long3(a32_cpu *c, uint32_t a, uint32_t u, int esz, uint64_t x, uint64_t y, uint64_t acc)
{
    int wide = esz * 2;
    int64_t xs = (a == 1 || a == 3) ? neon_sx(x, wide) : neon_sx(x, esz), ys = neon_sx(y, esz);
    uint64_t xu = x, yu = y;
    switch (a) {
    case 0: case 1: return u ? xu + yu : (uint64_t)(xs + ys);                                         /* VADDL VADDW */
    case 2: case 3: return u ? xu - yu : (uint64_t)(xs - ys);                                         /* VSUBL VSUBW */
    case 5: return acc + (u ? (xu > yu ? xu - yu : yu - xu) : (uint64_t)(xs > ys ? xs - ys : ys - xs));   /* VABAL */
    case 7: return u ? (xu > yu ? xu - yu : yu - xu) : (uint64_t)(xs > ys ? xs - ys : ys - xs);       /* VABDL */
    case 8: return acc + (u ? xu * yu : (uint64_t)(xs * ys));                                         /* VMLAL */
    case 10: return acc - (u ? xu * yu : (uint64_t)(xs * ys));                                        /* VMLSL */
    case 12: return u ? xu * yu : (uint64_t)(xs * ys);                                                /* VMULL */
    case 9: return esz == 32 ? neon_qadd64(c, acc, neon_sat_s(c, 2 * xs * ys, 64), false, false) : neon_sat_s(c, neon_sx(acc, wide) + 2 * xs * ys, wide);
    case 11: return esz == 32 ? neon_qadd64(c, acc, neon_sat_s(c, 2 * xs * ys, 64), false, true) : neon_sat_s(c, neon_sx(acc, wide) - 2 * xs * ys, wide);
    case 13: return neon_sat_s(c, 2 * xs * ys, wide);                                                 /* VQDMULL */
    default: return neon_pmul8(xu, yu);                                                               /* VMULL.P8 */
    }
}

/* VADDHN VSUBHN VRADDHN VRSUBHN (A 4 / 6): two wide elements to the narrow high half */
static inline uint64_t neon_hn(uint32_t a, uint32_t u, int esz, uint64_t x, uint64_t y)
{
    uint64_t s = (a == 4 ? x + y : x - y) + (u ? 1ull << (esz - 1) : 0);
    return (s >> esz) & neon_mask(esz);
}

/* ---- two registers, miscellaneous ---- */

/* one element: key is A << 5 | B >> 1 (bits 17:16 and 10:7) */
static inline bool neon_misc_ok(uint32_t key, int esz)
{
    switch (key) {
    case 0x08: case 0x09: case 0x0B: case 0x0E: case 0x0F: case 0x20: case 0x21: case 0x22: case 0x23: case 0x24:
    case 0x26: case 0x27: case 0x28: case 0x29: case 0x2A: case 0x2B: case 0x2C: case 0x2E: case 0x2F: case 0x6A:
    case 0x6B: case 0x6C: case 0x6D: case 0x6E: case 0x6F: return true;
    case 0x0A: return esz == 8;   /* VCNT */
    default: return false;        /* 0x68 / 0x69: the integer VRECPE / VRSQRTE */
    }
}

static inline uint64_t neon_misc(a32_cpu *c, uint32_t key, int esz, uint64_t x)
{
    int64_t s = neon_sx(x, esz);
    float f = neon_f32(x), o;
    int n = 0;
    switch (key) {
    case 0x08: for (int bit = esz - 2; bit >= 0 && ((x >> bit) & 1) == ((x >> (esz - 1)) & 1); bit--) n++; return (uint64_t)n;   /* VCLS */
    case 0x09: for (int bit = esz - 1; bit >= 0 && !((x >> bit) & 1); bit--) n++; return (uint64_t)n;                             /* VCLZ */
    case 0x0A: while (x) { n += (int)(x & 1); x >>= 1; } return (uint64_t)n;                                                     /* VCNT */
    case 0x0B: return ~x & neon_mask(esz);                                                    /* VMVN */
    case 0x0E: if (s == -((int64_t)1 << (esz - 1))) { c->fpscr |= NEON_QC; return neon_mask(esz) >> 1; } return (uint64_t)(s < 0 ? -s : s);   /* VQABS */
    case 0x0F: if (s == -((int64_t)1 << (esz - 1))) { c->fpscr |= NEON_QC; return neon_mask(esz) >> 1; } return (uint64_t)-s;                  /* VQNEG */
    case 0x20: return s > 0 ? neon_mask(esz) : 0;                                             /* VCGT #0 ... */
    case 0x21: return s >= 0 ? neon_mask(esz) : 0;
    case 0x22: return s == 0 ? neon_mask(esz) : 0;
    case 0x23: return s <= 0 ? neon_mask(esz) : 0;
    case 0x24: return s < 0 ? neon_mask(esz) : 0;
    case 0x26: return (uint64_t)(s < 0 ? -s : s);                                             /* VABS */
    case 0x27: return (uint64_t)-s;                                                           /* VNEG */
    case 0x28: return f > 0 ? ~0u : 0;                                                        /* float compares with 0 */
    case 0x29: return f >= 0 ? ~0u : 0;
    case 0x2A: return f == 0 ? ~0u : 0;
    case 0x2B: return f <= 0 ? ~0u : 0;
    case 0x2C: return f < 0 ? ~0u : 0;
    case 0x2E: return x & 0x7FFFFFFF;                                                         /* VABS.F32 */
    case 0x2F: return x ^ 0x80000000u;                                                        /* VNEG.F32 */
    case 0x6A: o = 1.0f / f; return neon_dn(o);                                             /* VRECPE (F) */
    case 0x6B: o = NEON_SQRTF(f); o = 1.0f / o; return neon_dn(o);                          /* VRSQRTE (F) */
    case 0x6C: o = (float)(int32_t)x; return neon_bits(o);                                    /* VCVT.F32.S32 */
    case 0x6D: o = (float)(uint32_t)x; return neon_bits(o);                                   /* VCVT.F32.U32 */
    case 0x6E: return neon_isnan((uint32_t)x) ? 0 : f >= 2147483647.0f ? 0x7FFFFFFF : f <= -2147483648.0f ? 0x80000000u : (uint32_t)(int32_t)f;   /* VCVT.S32.F32 */
    default: return neon_isnan((uint32_t)x) || f <= 0 ? 0 : f >= 4294967295.0f ? 0xFFFFFFFFu : (uint32_t)f;                                    /* VCVT.U32.F32 */
    }
}

/* VMOVN VQMOVUN VQMOVN (B 8-11): a wide element to a narrow one */
static inline uint64_t neon_movn(a32_cpu *c, uint32_t b, int esz, uint64_t x)
{
    if (b == 8) return x & neon_mask(esz);
    if (b == 9) return neon_sat_u(c, neon_sx(x, esz * 2), esz);
    if (b == 10) return neon_sat_s(c, neon_sx(x, esz * 2), esz);
    if (x > neon_mask(esz)) { c->fpscr |= NEON_QC; return neon_mask(esz); }
    return x;
}

/* VPADDL / VPADAL on a pair */
static inline uint64_t neon_paddl(bool uns, int esz, uint64_t x, uint64_t y)
{
    return uns ? x + y : (uint64_t)(neon_sx(x, esz) + neon_sx(y, esz));
}

/* ---- ARMv8 crypto: AES, SHA-1, SHA-256 (the ARM reference's pseudocode) ----
   A Q register is d[0] (bytes 0-7) and d[1] (bytes 8-15); 32-bit element e is bits 32e..32e+31.
   The operands are copied first: the destination may be a source. */

static inline uint32_t neon_ror32(uint32_t v, int n) { return (v >> n) | (v << (32 - n)); }
static inline void neon_q_to32(const uint64_t *q, uint32_t *w) { w[0] = (uint32_t)q[0]; w[1] = (uint32_t)(q[0] >> 32); w[2] = (uint32_t)q[1]; w[3] = (uint32_t)(q[1] >> 32); }
static inline void neon_32_to_q(const uint32_t *w, uint64_t *q) { q[0] = w[0] | (uint64_t)w[1] << 32; q[1] = w[2] | (uint64_t)w[3] << 32; }

static inline uint8_t neon_xtime(uint8_t b) { return (uint8_t)((b << 1) ^ ((b & 0x80) ? 0x1B : 0)); }
static inline uint8_t neon_gmul(uint8_t a, uint8_t b)
{
    uint8_t r = 0;
    for (; b; b >>= 1, a = neon_xtime(a)) if (b & 1) r ^= a;
    return r;
}

/* AESE (op 0), AESD (1), AESMC (2), AESIMC (3); the state's byte r + 4c is row r of column c */
static inline void neon_aes(uint32_t op, uint64_t *d, const uint64_t *m)
{
    static const uint8_t sbox[256] = {
        0x63, 0x7C, 0x77, 0x7B, 0xF2, 0x6B, 0x6F, 0xC5, 0x30, 0x01, 0x67, 0x2B, 0xFE, 0xD7, 0xAB, 0x76,
        0xCA, 0x82, 0xC9, 0x7D, 0xFA, 0x59, 0x47, 0xF0, 0xAD, 0xD4, 0xA2, 0xAF, 0x9C, 0xA4, 0x72, 0xC0,
        0xB7, 0xFD, 0x93, 0x26, 0x36, 0x3F, 0xF7, 0xCC, 0x34, 0xA5, 0xE5, 0xF1, 0x71, 0xD8, 0x31, 0x15,
        0x04, 0xC7, 0x23, 0xC3, 0x18, 0x96, 0x05, 0x9A, 0x07, 0x12, 0x80, 0xE2, 0xEB, 0x27, 0xB2, 0x75,
        0x09, 0x83, 0x2C, 0x1A, 0x1B, 0x6E, 0x5A, 0xA0, 0x52, 0x3B, 0xD6, 0xB3, 0x29, 0xE3, 0x2F, 0x84,
        0x53, 0xD1, 0x00, 0xED, 0x20, 0xFC, 0xB1, 0x5B, 0x6A, 0xCB, 0xBE, 0x39, 0x4A, 0x4C, 0x58, 0xCF,
        0xD0, 0xEF, 0xAA, 0xFB, 0x43, 0x4D, 0x33, 0x85, 0x45, 0xF9, 0x02, 0x7F, 0x50, 0x3C, 0x9F, 0xA8,
        0x51, 0xA3, 0x40, 0x8F, 0x92, 0x9D, 0x38, 0xF5, 0xBC, 0xB6, 0xDA, 0x21, 0x10, 0xFF, 0xF3, 0xD2,
        0xCD, 0x0C, 0x13, 0xEC, 0x5F, 0x97, 0x44, 0x17, 0xC4, 0xA7, 0x7E, 0x3D, 0x64, 0x5D, 0x19, 0x73,
        0x60, 0x81, 0x4F, 0xDC, 0x22, 0x2A, 0x90, 0x88, 0x46, 0xEE, 0xB8, 0x14, 0xDE, 0x5E, 0x0B, 0xDB,
        0xE0, 0x32, 0x3A, 0x0A, 0x49, 0x06, 0x24, 0x5C, 0xC2, 0xD3, 0xAC, 0x62, 0x91, 0x95, 0xE4, 0x79,
        0xE7, 0xC8, 0x37, 0x6D, 0x8D, 0xD5, 0x4E, 0xA9, 0x6C, 0x56, 0xF4, 0xEA, 0x65, 0x7A, 0xAE, 0x08,
        0xBA, 0x78, 0x25, 0x2E, 0x1C, 0xA6, 0xB4, 0xC6, 0xE8, 0xDD, 0x74, 0x1F, 0x4B, 0xBD, 0x8B, 0x8A,
        0x70, 0x3E, 0xB5, 0x66, 0x48, 0x03, 0xF6, 0x0E, 0x61, 0x35, 0x57, 0xB9, 0x86, 0xC1, 0x1D, 0x9E,
        0xE1, 0xF8, 0x98, 0x11, 0x69, 0xD9, 0x8E, 0x94, 0x9B, 0x1E, 0x87, 0xE9, 0xCE, 0x55, 0x28, 0xDF,
        0x8C, 0xA1, 0x89, 0x0D, 0xBF, 0xE6, 0x42, 0x68, 0x41, 0x99, 0x2D, 0x0F, 0xB0, 0x54, 0xBB, 0x16,
    };
    static const uint8_t isbox[256] = {
        0x52, 0x09, 0x6A, 0xD5, 0x30, 0x36, 0xA5, 0x38, 0xBF, 0x40, 0xA3, 0x9E, 0x81, 0xF3, 0xD7, 0xFB,
        0x7C, 0xE3, 0x39, 0x82, 0x9B, 0x2F, 0xFF, 0x87, 0x34, 0x8E, 0x43, 0x44, 0xC4, 0xDE, 0xE9, 0xCB,
        0x54, 0x7B, 0x94, 0x32, 0xA6, 0xC2, 0x23, 0x3D, 0xEE, 0x4C, 0x95, 0x0B, 0x42, 0xFA, 0xC3, 0x4E,
        0x08, 0x2E, 0xA1, 0x66, 0x28, 0xD9, 0x24, 0xB2, 0x76, 0x5B, 0xA2, 0x49, 0x6D, 0x8B, 0xD1, 0x25,
        0x72, 0xF8, 0xF6, 0x64, 0x86, 0x68, 0x98, 0x16, 0xD4, 0xA4, 0x5C, 0xCC, 0x5D, 0x65, 0xB6, 0x92,
        0x6C, 0x70, 0x48, 0x50, 0xFD, 0xED, 0xB9, 0xDA, 0x5E, 0x15, 0x46, 0x57, 0xA7, 0x8D, 0x9D, 0x84,
        0x90, 0xD8, 0xAB, 0x00, 0x8C, 0xBC, 0xD3, 0x0A, 0xF7, 0xE4, 0x58, 0x05, 0xB8, 0xB3, 0x45, 0x06,
        0xD0, 0x2C, 0x1E, 0x8F, 0xCA, 0x3F, 0x0F, 0x02, 0xC1, 0xAF, 0xBD, 0x03, 0x01, 0x13, 0x8A, 0x6B,
        0x3A, 0x91, 0x11, 0x41, 0x4F, 0x67, 0xDC, 0xEA, 0x97, 0xF2, 0xCF, 0xCE, 0xF0, 0xB4, 0xE6, 0x73,
        0x96, 0xAC, 0x74, 0x22, 0xE7, 0xAD, 0x35, 0x85, 0xE2, 0xF9, 0x37, 0xE8, 0x1C, 0x75, 0xDF, 0x6E,
        0x47, 0xF1, 0x1A, 0x71, 0x1D, 0x29, 0xC5, 0x89, 0x6F, 0xB7, 0x62, 0x0E, 0xAA, 0x18, 0xBE, 0x1B,
        0xFC, 0x56, 0x3E, 0x4B, 0xC6, 0xD2, 0x79, 0x20, 0x9A, 0xDB, 0xC0, 0xFE, 0x78, 0xCD, 0x5A, 0xF4,
        0x1F, 0xDD, 0xA8, 0x33, 0x88, 0x07, 0xC7, 0x31, 0xB1, 0x12, 0x10, 0x59, 0x27, 0x80, 0xEC, 0x5F,
        0x60, 0x51, 0x7F, 0xA9, 0x19, 0xB5, 0x4A, 0x0D, 0x2D, 0xE5, 0x7A, 0x9F, 0x93, 0xC9, 0x9C, 0xEF,
        0xA0, 0xE0, 0x3B, 0x4D, 0xAE, 0x2A, 0xF5, 0xB0, 0xC8, 0xEB, 0xBB, 0x3C, 0x83, 0x53, 0x99, 0x61,
        0x17, 0x2B, 0x04, 0x7E, 0xBA, 0x77, 0xD6, 0x26, 0xE1, 0x69, 0x14, 0x63, 0x55, 0x21, 0x0C, 0x7D,
    };
    uint8_t s[16], t[16];
    for (int k = 0; k < 16; k++) s[k] = (uint8_t)(m[k >> 3] >> (8 * (k & 7)));
    if (op < 2) {
        for (int k = 0; k < 16; k++) s[k] ^= (uint8_t)(d[k >> 3] >> (8 * (k & 7)));
        for (int r = 0; r < 4; r++)
            for (int col = 0; col < 4; col++)   /* (Inv)ShiftRows, then (Inv)SubBytes */
                t[r + 4 * col] = op ? isbox[s[r + 4 * ((col - r + 4) & 3)]] : sbox[s[r + 4 * ((col + r) & 3)]];
    } else {
        for (int col = 0; col < 4; col++) {   /* (Inv)MixColumns */
            const uint8_t *x = s + 4 * col;
            for (int r = 0; r < 4; r++)
                t[4 * col + r] = op == 2 ? (uint8_t)(neon_gmul(x[r], 2) ^ neon_gmul(x[(r + 1) & 3], 3) ^ x[(r + 2) & 3] ^ x[(r + 3) & 3])
                                         : (uint8_t)(neon_gmul(x[r], 14) ^ neon_gmul(x[(r + 1) & 3], 11) ^ neon_gmul(x[(r + 2) & 3], 13) ^ neon_gmul(x[(r + 3) & 3], 9));
        }
    }
    d[0] = d[1] = 0;
    for (int k = 0; k < 16; k++) d[k >> 3] |= (uint64_t)t[k] << (8 * (k & 7));
}

static inline uint32_t neon_sha_choose(uint32_t x, uint32_t y, uint32_t z) { return ((y ^ z) & x) ^ z; }
static inline uint32_t neon_sha_parity(uint32_t x, uint32_t y, uint32_t z) { return x ^ y ^ z; }
static inline uint32_t neon_sha_majority(uint32_t x, uint32_t y, uint32_t z) { return (x & y) | ((x | y) & z); }

/* three registers (A 12, B 0, Q): op is U << 2 | size: SHA1C 0, SHA1P 1, SHA1M 2, SHA1SU0 3,
   SHA256H 4, SHA256H2 5, SHA256SU1 6 (7 is undefined) */
static inline void neon_sha3(uint32_t op, uint64_t *qd, const uint64_t *qn, const uint64_t *qm)
{
    uint32_t x[4], y[4], w[4], r[4];
    neon_q_to32(qd, x);
    neon_q_to32(qn, y);
    neon_q_to32(qm, w);
    if (op <= 2) {   /* SHA1C SHA1P SHA1M: X is abcd, Y's element 0 is e */
        uint32_t e = y[0];
        for (int k = 0; k < 4; k++) {
            uint32_t t = op == 0 ? neon_sha_choose(x[1], x[2], x[3]) : op == 1 ? neon_sha_parity(x[1], x[2], x[3])
                                                                                : neon_sha_majority(x[1], x[2], x[3]);
            uint32_t top;
            e = e + neon_ror32(x[0], 27) + t + w[k];
            x[1] = neon_ror32(x[1], 2);
            top = x[3];   /* the 160 bits e:X rotated left by 32 */
            x[3] = x[2]; x[2] = x[1]; x[1] = x[0]; x[0] = e;
            e = top;
        }
        neon_32_to_q(x, qd);
        return;
    }
    if (op == 3) {   /* SHA1SU0 */
        r[0] = x[2]; r[1] = x[3]; r[2] = y[0]; r[3] = y[1];
        for (int k = 0; k < 4; k++) r[k] ^= x[k] ^ w[k];
        neon_32_to_q(r, qd);
        return;
    }
    if (op == 4 || op == 5) {   /* SHA256H: hash(X = Qd, Y = Qn), part 1; SHA256H2: hash(X = Qn, Y = Qd), part 2 */
        uint32_t *a = op == 4 ? x : y, *b = op == 4 ? y : x;
        for (int k = 0; k < 4; k++) {
            uint32_t chs = neon_sha_choose(b[0], b[1], b[2]), maj = neon_sha_majority(a[0], a[1], a[2]);
            uint32_t t = b[3] + (neon_ror32(b[0], 6) ^ neon_ror32(b[0], 11) ^ neon_ror32(b[0], 25)) + chs + w[k];
            uint32_t ta, tb;
            a[3] = t + a[3];
            b[3] = t + (neon_ror32(a[0], 2) ^ neon_ror32(a[0], 13) ^ neon_ror32(a[0], 22)) + maj;
            ta = a[3]; tb = b[3];   /* the 256 bits Y:X rotated left by 32 */
            a[3] = a[2]; a[2] = a[1]; a[1] = a[0]; a[0] = tb;
            b[3] = b[2]; b[2] = b[1]; b[1] = b[0]; b[0] = ta;
        }
        neon_32_to_q(op == 4 ? a : b, qd);
        return;
    }
    {   /* SHA256SU1: X = Qd, Y = Qn, W = Qm */
        uint32_t t0[4] = {y[1], y[2], y[3], w[0]};
        for (int k = 0; k < 4; k++) {
            uint32_t el = k < 2 ? w[k + 2] : r[k - 2];
            el = neon_ror32(el, 17) ^ neon_ror32(el, 19) ^ (el >> 10);
            r[k] = el + x[k] + t0[k];
        }
        neon_32_to_q(r, qd);
    }
}

/* two registers: SHA1H (0), SHA1SU1 (1), SHA256SU0 (2) */
static inline void neon_sha2(uint32_t op, uint64_t *qd, const uint64_t *qm)
{
    uint32_t x[4], y[4], r[4];
    neon_q_to32(qd, x);
    neon_q_to32(qm, y);
    if (op == 0) {
        r[0] = neon_ror32(y[0], 2); r[1] = r[2] = r[3] = 0;
    } else if (op == 1) {
        uint32_t t[4];
        for (int k = 0; k < 4; k++) t[k] = x[k] ^ (k < 3 ? y[k + 1] : 0);
        r[0] = neon_ror32(t[0], 31); r[1] = neon_ror32(t[1], 31); r[2] = neon_ror32(t[2], 31);
        r[3] = neon_ror32(t[3], 31) ^ neon_ror32(t[0], 30);
    } else {
        uint32_t t[4] = {x[1], x[2], x[3], y[0]};
        for (int k = 0; k < 4; k++) r[k] = (neon_ror32(t[k], 7) ^ neon_ror32(t[k], 18) ^ (t[k] >> 3)) + x[k];
    }
    neon_32_to_q(r, qd);
}

#endif
