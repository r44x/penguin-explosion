/* 32-bit ARM (ARMv8 AArch32, A32 instruction set) interpreter: the fallback for code the
   recompiler doesn't cover, and the reference the recompiled code is checked against. */
#ifndef PEN_CPU_A32_H
#define PEN_CPU_A32_H

#include <stdbool.h>
#include <stdint.h>

#define A32_HIST 64

typedef enum {
    A32_OK = 0,        /* step budget used up */
    A32_SVC,           /* supervisor call: svc_imm is the number, pc is past the instruction */
    A32_UNDEF,         /* an instruction the interpreter doesn't know (pc points at it) */
    A32_FAULT,         /* bad memory access (fault_addr); pc points at the instruction */
    A32_BKPT,
    A32_HALT,          /* stopped from outside (a32_cpu.halt) */
} a32_stop;

typedef struct a32_cpu {
    uint32_t r[16];             /* r[15] reads as the instruction address + 8 while executing */
    uint32_t pc;                /* address of the next instruction */
    uint8_t n, z, c, v, q;
    uint8_t ge;                 /* GE[3:0] */
    bool thumb;
    union {
        uint64_t d[32];
        uint32_t s[64];         /* s[2k], s[2k+1] are the halves of d[k] (little-endian host) */
        float f[64];
        double df[32];
    } vfp;
    uint32_t fpscr;             /* without NZCV, kept in fn..fv */
    uint8_t fn, fz, fc, fv;
    uint32_t tpidrurw, tpidruro;
    uint32_t excl_addr;
    bool excl_valid;
    uint64_t excl_val;          /* what LDREX read: STREX swaps only if memory still holds it */
    volatile bool halt;
    /* filled when the CPU stops */
    uint32_t svc_imm;
    uint32_t fault_addr;
    uint32_t stop_insn;
    uint64_t steps;             /* instructions executed in total */
    uint64_t steps_end;         /* a32_run's budget: recompiled code returns once steps reaches it */
    uint64_t (*ticks)(void);    /* CNTPCT/CNTVCT (19.2 MHz); NULL reads 0 */
    uint32_t *hist;             /* debugging: when set, the last A32_HIST instruction addresses */
    uint32_t hist_pos;
    /* statistics (part of steps): instructions the interpreter's loop ran (code no recompiled
       library covers), and single instructions recompiled code handed to the interpreter (NEON...) */
    uint64_t interp_steps;
    uint64_t single_steps;
    uint64_t other_steps;       /* interpreted outside the game's modules (the HLE thunks) */
    bool at_check;              /* the last thing run was a taken backward B/Bcc (see a32_exact_slices) */
} a32_cpu;

/* Deterministic mode: a32_run's budget ends only at a taken backward B/Bcc, the one place recompiled
   code checks it, so a slice ends at the same instruction whichever code is recompiled (the
   interpreter would otherwise stop at the exact count and recompiled code at its next check, and the
   threads' turns, the virtual clock and the sound would move with every recompile). A32_SLICE_CAP
   more instructions end it anyway, for code that loops without such a branch. */
extern bool a32_exact_slices;
#define A32_SLICE_CAP 20000000u

/* Recompiled code: a function for the code at an address, entered with pc at that address. It runs
   until it leaves the code it covers, the budget is used up or something stops the CPU, and returns
   like a32_run (A32_OK to carry on at pc). */
typedef a32_stop (*a32_native_fn)(a32_cpu *c);
/* Set by the recompiled-code runtime: the function for an address, or NULL to interpret it. */
extern a32_native_fn (*a32_native_lookup)(uint32_t pc);
/* Set by the runtime: called when the interpreter starts a function (PUSH {..., lr}) or code the
   native code jumped to that no recompiled code covers, so the next recompile can include it. */
extern void (*a32_uncompiled_hook)(uint32_t pc);
/* The game's modules (set with the recompiled code): interpreted instructions outside them count
   as other_steps, not interp_steps. */
extern uint32_t a32_game_lo, a32_game_hi;

void a32_reset(a32_cpu *c);
/* ARMv8 rounding of VRINTA/N/P/M and VCVTA/N/P/M: rm 0 = nearest, ties away; 1 = nearest even; 2 = +inf; 3 = -inf. */
double a32_round_rm(double v, uint32_t rm);
/* One instruction, already fetched: r[15] and pc must be set as a32_run sets them (the address
   + 8 and + 4). The interpreter fallback for recompiled code. */
a32_stop a32_exec(a32_cpu *c, uint32_t ins);
/* The interpreter's compare-and-swap on guest memory (STREX) and full fence, for recompiled code. */
bool a32_cas(uint32_t a, unsigned size, uint64_t expect, uint64_t val);
void a32_fence(void);
/* A float rounded to an integral value by an FPSCR rounding mode (0 nearest, 1 +inf, 2 -inf, 3 zero):
   VCVTR and VRINT, for the recompiled code too. */
double a32_round(double v, uint32_t mode);
/* Inside a32_run: carries on (native code or the interpreter) until the code returns to ret, the
   budget is used up (A32_OK with pc elsewhere) or the CPU stops. Recompiled code calls code it
   can't call directly through this, then goes on natively when the call has returned. */
a32_stop a32_call(a32_cpu *c, uint32_t ret);
/* Runs until something stops it or max_steps instructions have run. */
a32_stop a32_run(a32_cpu *c, uint64_t max_steps);
uint32_t a32_cpsr(const a32_cpu *c);
void a32_set_cpsr(a32_cpu *c, uint32_t v);
const char *a32_stop_name(a32_stop s);

#endif
