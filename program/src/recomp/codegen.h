/* The A32 recompiler's code generator: turns the guest code reachable from a set of entry points
   into C (one C function per guest function, entered at any of its block starts), for penguin-tcc. */
#ifndef PEN_RECOMP_CODEGEN_H
#define PEN_RECOMP_CODEGEN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    const char *name;            /* C identifier: the module's exported function is pen_module_<name> */
    const char *build_id;        /* recorded in the module, checked when it's loaded */
    uint32_t text, text_size;    /* the code range, in guest memory (read through g_mem) */
    const uint32_t *entries;     /* known function entries (symbols, data pointers, the start) */
    size_t nentries;
    int funcs_per_file;          /* 0: a default */
} cg_module;

typedef struct {
    int functions, files;
    uint64_t instructions;       /* emitted (shared code counts once per function holding it) */
    uint64_t native;             /* of which turned into C; the rest call the interpreter */
    uint64_t entries;            /* addresses the module can be entered at */
} cg_stats;

/* Writes <out_dir>/<name>_<n>.c (n from 0) and returns true; files lists them (caller frees each
   and the array). */
bool cg_generate(const cg_module *m, const char *out_dir, char ***files, cg_stats *st, char *msg, size_t cap);

#endif
