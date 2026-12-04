/* A32 integer operations shared by the interpreter (a32.c) and the recompiled code (built by
   penguin-tcc), so both give the same results: saturation, the parallel add/subtract family, the
   media instructions with lanes. No C library. */
#ifndef PEN_CPU_A32_OPS_H
#define PEN_CPU_A32_OPS_H

#ifdef PEN_GENERATED
#include "a32.h"
#else
#include "cpu/a32.h"
#endif

/* to bits signed / unsigned bits, *sat set when it saturates (left alone otherwise) */
static inline int32_t a32o_sat_s(int64_t v, int bits, int *sat)
{
    int64_t hi = ((int64_t)1 << (bits - 1)) - 1, lo = -((int64_t)1 << (bits - 1));
    if (v > hi) { *sat = 1; return (int32_t)hi; }
    if (v < lo) { *sat = 1; return (int32_t)lo; }
    return (int32_t)v;
}

static inline uint32_t a32o_sat_u(int64_t v, int bits, int *sat)
{
    int64_t hi = ((int64_t)1 << bits) - 1;
    if (v > hi) { *sat = 1; return (uint32_t)hi; }
    if (v < 0) { *sat = 1; return 0; }
    return (uint32_t)v;
}

/* QADD QSUB QDADD QDSUB (op: bit 0 subtract, bit 1 double n first); Q set when it saturates */
static inline uint32_t a32o_qadd(a32_cpu *c, uint32_t n32, uint32_t m32, uint32_t op)
{
    int sat = 0;
    int64_t n = (int32_t)n32, m = (int32_t)m32;
    uint32_t r;
    if (op & 2) n = a32o_sat_s(n * 2, 32, &sat);
    r = (uint32_t)a32o_sat_s(op & 1 ? m - n : m + n, 32, &sat);
    if (sat) c->q = 1;
    return r;
}

/* SADD16 UQSUB8 SHADD16 ...: prefix 1 S, 2 Q, 3 SH, 5 U, 6 UQ, 7 UH (the plain ones set GE);
   op 0 ADD16, 1 ASX, 2 SAX, 3 SUB16, 4 ADD8, 7 SUB8 (5 and 6, and prefix 0 or 4, are undefined) */
static inline bool a32o_parallel_ok(uint32_t prefix, uint32_t op) { return (prefix & 3) && op != 5 && op != 6; }

static inline uint32_t a32o_parallel(a32_cpu *c, uint32_t prefix, uint32_t op, uint32_t a, uint32_t b)
{
    uint32_t res = 0, kind = prefix & 3;   /* 1 plain, 2 saturating, 3 halving */
    int uns = (prefix & 4) != 0;
    uint8_t ge = 0;
    int lanes = (op == 4 || op == 7) ? 4 : 2, bits = 32 / lanes;
    for (int k = 0; k < lanes; k++) {
        int64_t x, y, r;
        uint32_t mask = (1u << bits) - 1;
        int sub, kb = k;
        /* ASX: lane 0 subtracts a0 - b1, lane 1 adds a1 + b0; SAX the other way round */
        if (op == 1 || op == 2) kb = 1 - k;
        x = (a >> (k * bits)) & mask;
        y = (b >> (kb * bits)) & mask;
        if (!uns) {
            x = bits == 8 ? (int8_t)x : (int16_t)x;
            y = bits == 8 ? (int8_t)y : (int16_t)y;
        }
        switch (op) {
        case 0: case 4: sub = 0; break;
        case 3: case 7: sub = 1; break;
        case 1: sub = k == 0; break;
        default: sub = k == 1; break;
        }
        r = sub ? x - y : x + y;
        if (kind == 1) {
            if (uns ? (sub ? r >= 0 : r >= ((int64_t)1 << bits)) : r >= 0)
                ge |= (uint8_t)((bits == 8 ? 1 : 3) << (k * (bits / 8)));
        } else if (kind == 2) {
            int sat;
            r = uns ? (int64_t)a32o_sat_u(r, bits, &sat) : a32o_sat_s(r, bits, &sat);
        } else {
            r >>= 1;
        }
        res |= ((uint32_t)r & mask) << (k * bits);
    }
    if (kind == 1) c->ge = ge;
    return res;
}

/* SSAT / USAT of v (already shifted) to n: Q set when it saturates */
static inline uint32_t a32o_ssat(a32_cpu *c, int32_t v, uint32_t n, int uns)
{
    int sat = 0;
    uint32_t r = uns ? a32o_sat_u(v, (int)n, &sat) : (uint32_t)a32o_sat_s(v, (int)n + 1, &sat);
    if (sat) c->q = 1;
    return r;
}

/* SSAT16 / USAT16 */
static inline uint32_t a32o_ssat16(a32_cpu *c, uint32_t v, uint32_t n, int uns)
{
    int sat = 0;
    uint32_t r = 0;
    for (int k = 0; k < 2; k++) {
        int32_t h = (int16_t)(v >> (16 * k));
        uint32_t x = uns ? a32o_sat_u(h, (int)n, &sat) : (uint32_t)a32o_sat_s(h, (int)n + 1, &sat);
        r |= (x & 0xFFFF) << (16 * k);
    }
    if (sat) c->q = 1;
    return r;
}

/* SEL by the GE flags */
static inline uint32_t a32o_sel(uint8_t ge, uint32_t a, uint32_t b)
{
    uint32_t r = 0;
    for (int k = 0; k < 4; k++) r |= ((ge >> k & 1) ? a : b) & (0xFFu << (k * 8));
    return r;
}

/* USAD8: the sum of absolute byte differences */
static inline uint32_t a32o_usad8(uint32_t a, uint32_t b)
{
    uint32_t s = 0;
    for (int k = 0; k < 4; k++) {
        int x = (int)(a >> (8 * k) & 0xFF) - (int)(b >> (8 * k) & 0xFF);
        s += (uint32_t)(x < 0 ? -x : x);
    }
    return s;
}

/* SMLAD SMLSD SMUAD SMUSD (op2 bit 0: swap m's halves, bit 1: subtract): the dual 16-bit product sum */
static inline int64_t a32o_dual(uint32_t vn, uint32_t vm, uint32_t op2)
{
    int64_t p1, p2;
    if (op2 & 1) vm = vm >> 16 | vm << 16;
    p1 = (int64_t)(int16_t)vn * (int16_t)vm;
    p2 = (int64_t)(int16_t)(vn >> 16) * (int16_t)(vm >> 16);
    return (op2 & 2) ? p1 - p2 : p1 + p2;
}

/* SXTB16 / UXTB16 and their 16-bit adds */
static inline uint32_t a32o_sxtb16(uint32_t v) { return (uint32_t)(uint16_t)(int16_t)(int8_t)v | (uint32_t)(uint16_t)(int16_t)(int8_t)(v >> 16) << 16; }
static inline uint32_t a32o_add16x2(uint32_t a, uint32_t b) { return ((a + b) & 0xFFFF) | ((((a >> 16) + (b >> 16)) & 0xFFFF) << 16); }

#endif
