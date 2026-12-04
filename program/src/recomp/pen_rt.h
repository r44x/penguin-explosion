/* The interface between recompiled modules (generated C, built by penguin-tcc into a .dll / .so)
   and Penguin Explosion. Generated code includes this, cpu/a32.h, cpu/neon_ops.h and cpu/a32_ops.h only: no C library. */
#ifndef PEN_RECOMP_PEN_RT_H
#define PEN_RECOMP_PEN_RT_H

#ifdef PEN_GENERATED   /* generated code: the headers sit together next to penguin-tcc */
#include "a32.h"
#else
#include "cpu/a32.h"
#endif

/* Bump whenever this interface, a32_cpu's layout or the generated code's conventions change:
   modules built for another ABI are refused (and rebuilt). */
#define PEN_MODULE_ABI 9

typedef struct {
    uint8_t *mem;                                 /* guest memory: guest address a is mem + a */
    const uint8_t *perm;                          /* one byte per 4 KiB page: 1 read, 2 write, 4 execute */
    a32_stop (*exec)(a32_cpu *c, uint32_t ins);   /* the interpreter, for one instruction */
    a32_stop (*call)(a32_cpu *c, uint32_t ret);   /* run until the code returns to ret (a32_call) */
    /* what the modules can't do without a C library, done as the interpreter does it */
    bool (*cas)(uint32_t a, unsigned size, uint64_t expect, uint64_t val);   /* STREX: swaps if memory still holds expect */
    void (*fence)(void);                          /* DMB DSB ISB, acquire and release */
    double (*sqrt)(double);                       /* the host C library's, as the interpreter calls them */
    double (*fma)(double, double, double);
    float (*fmaf)(float, float, float);
    double (*round)(double v, uint32_t mode);     /* a32_round: VCVTR and VRINT in the FPSCR's mode */
    double (*round_rm)(double v, uint32_t rm);    /* a32_round_rm: VRINTA/N/P/M, VCVTA/N/P/M */
    double (*minmax)(double a, double b, uint32_t min);   /* VMAXNM / VMINNM (fmax / fmin) */
    float (*minmaxf)(float a, float b, uint32_t min);
} pen_rt;

typedef struct {
    uint32_t pc;                                  /* an address the function can be entered at */
    a32_native_fn fn;
} pen_entry;

typedef struct {
    int abi;                                      /* PEN_MODULE_ABI */
    const char *build_id;                         /* the NSO it was generated from (40 hex digits) */
    int count;
    const pen_entry *entries;                     /* sorted by pc */
} pen_module;

#endif
