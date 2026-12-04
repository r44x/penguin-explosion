/* Maxwell (GM20B, the Switch's GPU) shader code: instruction decoding and disassembly.
   The translator to GLSL (maxwell_glsl.c) builds on this. Encodings follow the public
   documentation of the Maxwell ISA (nouveau's envydis gm107 tables and NVIDIA's open-gpu-doc). */
#ifndef PEN_GPU_MAXWELL_H
#define PEN_GPU_MAXWELL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    MX_UNKNOWN = 0,
#define MX_OP(name, pattern) MX_##name,
#include "gpu/maxwell_ops.inc"
#undef MX_OP
    MX_COUNT
} mx_op;

const char *mx_name(mx_op op);
mx_op mx_decode(uint64_t insn);

/* Bit fields. */
static inline uint32_t mx_bits(uint64_t i, int lo, int n) { return (uint32_t)((i >> lo) & ((1ull << n) - 1)); }
static inline bool mx_bit(uint64_t i, int b) { return (i >> b) & 1; }

/* The program: the shader program header (SPH, 20 words) and the instructions after it.
   code points at glslc's code header (0x30 bytes, magic 0x12345678) or straight at the SPH. */
typedef struct {
    uint32_t sph[20];
    const uint64_t *insn;   /* scheduling words included: every fourth word, from index 0 */
    size_t count;           /* 64-bit words */
    int stage;              /* 0 vertex, 1 fragment, 2 geometry, 3 tess control, 4 tess evaluation */
} mx_program;

bool mx_program_parse(mx_program *p, const uint8_t *code, size_t len);
/* True for the scheduling (control) words that start each group of four. */
static inline bool mx_is_sched(size_t index) { return (index & 3) == 0; }

/* One line of disassembly for the instruction at index (index is in 64-bit words). */
void mx_disasm(const mx_program *p, size_t index, char *out, size_t cap);

#endif
