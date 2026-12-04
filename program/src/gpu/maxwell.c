#include "gpu/maxwell.h"

#include <stdio.h>
#include <string.h>

typedef struct {
    const char *name, *pattern;
    uint16_t mask, value;
    int fixed;
} op_info;

static op_info ops[] = {
    {"?", "", 0, 0, 0},
#define MX_OP(name, pattern) {#name, pattern, 0, 0, 0},
#include "gpu/maxwell_ops.inc"
#undef MX_OP
};

static int order[MX_COUNT];   /* most specific first */
static bool ready;

static void init(void)
{
    int n = 0;
    for (int i = 1; i < MX_COUNT; i++) {
        op_info *o = &ops[i];
        for (int b = 0; b < 16; b++) {
            char c = o->pattern[b];
            if (c == '0' || c == '1') {
                o->mask |= (uint16_t)(1u << (15 - b));
                if (c == '1') o->value |= (uint16_t)(1u << (15 - b));
                o->fixed++;
            }
        }
        order[n++] = i;
    }
    for (int i = 1; i < n; i++)   /* insertion sort by fixed bits, descending */
        for (int j = i; j > 0 && ops[order[j]].fixed > ops[order[j - 1]].fixed; j--) {
            int t = order[j];
            order[j] = order[j - 1];
            order[j - 1] = t;
        }
    ready = true;
}

mx_op mx_decode(uint64_t insn)
{
    uint16_t top = (uint16_t)(insn >> 48);
    if (!ready) init();
    for (int k = 0; k < MX_COUNT - 1; k++) {
        const op_info *o = &ops[order[k]];
        if ((top & o->mask) == o->value) return (mx_op)order[k];
    }
    return MX_UNKNOWN;
}

const char *mx_name(mx_op op) { return op < MX_COUNT ? ops[op].name : "?"; }

bool mx_program_parse(mx_program *p, const uint8_t *code, size_t len)
{
    size_t off = 0;
    memset(p, 0, sizeof *p);
    if (len >= 0x30 && code[0] == 0x78 && code[1] == 0x56 && code[2] == 0x34 && code[3] == 0x12)
        off = 0x30;   /* glslc's code header */
    if (len < off + 0x50 + 8) return false;
    memcpy(p->sph, code + off, sizeof p->sph);
    /* SPH word 0: bits 0-4 type (1 VTG, 2 pixel), bits 10-13 shader type (1 vertex, 2 tess control,
       3 tess evaluation, 4 geometry, 5 pixel) */
    switch ((p->sph[0] >> 10) & 15) {
    case 1: p->stage = 0; break;
    case 2: p->stage = 3; break;
    case 3: p->stage = 4; break;
    case 4: p->stage = 2; break;
    case 5: p->stage = 1; break;
    default: return false;
    }
    p->insn = (const uint64_t *)(code + off + 0x50);
    p->count = (len - off - 0x50) / 8;
    /* stop after the last EXIT that is followed by the terminating self-branch */
    for (size_t i = 0; i < p->count; i++) {
        if (mx_is_sched(i)) continue;
        if (mx_decode(p->insn[i]) == MX_BRA && (mx_bits(p->insn[i], 20, 24) == 0xFFFFF8 || mx_bits(p->insn[i], 20, 24) == 0xFFFFF0)) {
            p->count = (i | 3) + 1;
            break;
        }
    }
    return true;
}

/* ---- disassembly ---- */

static int sx(uint32_t v, int bits) { return (int)(v << (32 - bits)) >> (32 - bits); }

static void reg(char *s, size_t cap, uint32_t r)
{
    if (r == 255) snprintf(s, cap, "RZ");
    else snprintf(s, cap, "R%u", r);
}

static void pred(char *s, size_t cap, uint32_t p, bool neg)
{
    snprintf(s, cap, "%sP%s", neg ? "!" : "", p == 7 ? "T" : (char[]){(char)('0' + p), 0});
}

/* operand B by the instruction's form */
static void operand_b(uint64_t i, const char *name, char *s, size_t cap)
{
    size_t n = strlen(name);
    if (n > 2 && strcmp(name + n - 2, "_c") == 0) {
        snprintf(s, cap, "c[0x%X][0x%X]", mx_bits(i, 34, 5), mx_bits(i, 20, 14) * 4);
    } else if (n > 2 && strcmp(name + n - 2, "_i") == 0) {
        uint32_t imm = mx_bits(i, 20, 19) | (mx_bit(i, 56) ? 0x80000u : 0);
        if (name[0] == 'F' || strncmp(name, "RRO", 3) == 0) {
            uint32_t bits = imm << 12;
            float f;
            memcpy(&f, &bits, 4);
            snprintf(s, cap, "%g", (double)f);
        } else {
            snprintf(s, cap, "%d", sx(imm, 20));
        }
    } else if (n > 3 && strcmp(name + n - 3, "_rc") == 0) {
        reg(s, cap, mx_bits(i, 39, 8));
    } else if (n > 3 && strcmp(name + n - 3, "_cr") == 0) {
        snprintf(s, cap, "c[0x%X][0x%X]", mx_bits(i, 34, 5), mx_bits(i, 20, 14) * 4);
    } else {
        reg(s, cap, mx_bits(i, 20, 8));
    }
}

void mx_disasm(const mx_program *p, size_t index, char *out, size_t cap)
{
    uint64_t i = p->insn[index];
    mx_op op = mx_decode(i);
    const char *name = mx_name(op);
    char g[16] = "", d[8], a[8], b[48], c[8], extra[96] = "";
    if (mx_is_sched(index)) {
        snprintf(out, cap, "%04zX  %016llX  (scheduling)", index * 8, (unsigned long long)i);
        return;
    }
    if (mx_bits(i, 16, 4) != 7) {
        char pp[8];
        pred(pp, sizeof pp, mx_bits(i, 16, 3), mx_bit(i, 19));
        snprintf(g, sizeof g, "@%s ", pp);
    }
    reg(d, sizeof d, mx_bits(i, 0, 8));
    reg(a, sizeof a, mx_bits(i, 8, 8));
    operand_b(i, name, b, sizeof b);
    reg(c, sizeof c, mx_bits(i, 39, 8));
    switch (op) {
    case MX_IPA: {
        static const char *const modes[4] = {"PASS", "MUL", "CONST", "SC"};
        snprintf(extra, sizeof extra, "%s, a[0x%X] (mode %s), multiplier %s", d, mx_bits(i, 28, 10), modes[mx_bits(i, 54, 2)], b);
        break;
    }
    case MX_ALD: case MX_AST:
        snprintf(extra, sizeof extra, "%s, a[0x%X] x%u, index %s", d, mx_bits(i, 20, 10), mx_bits(i, 47, 2) + 1, a);
        break;
    case MX_MUFU: {
        static const char *const fns[16] = {"COS", "SIN", "EX2", "LG2", "RCP", "RSQ", "RCP64H", "RSQ64H", "SQRT"};
        snprintf(extra, sizeof extra, "%s %s, %s", fns[mx_bits(i, 20, 4)] ? fns[mx_bits(i, 20, 4)] : "?", d, a);
        break;
    }
    case MX_MOV32I:
        snprintf(extra, sizeof extra, "%s, 0x%08X", d, mx_bits(i, 20, 32));
        break;
    case MX_FADD32I: case MX_FMUL32I: case MX_FFMA32I: case MX_IADD32I: case MX_LOP32I: case MX_ISCADD32I: {
        uint32_t v = mx_bits(i, 20, 32);
        float f;
        memcpy(&f, &v, 4);
        snprintf(extra, sizeof extra, "%s, %s, 0x%08X (%g)", d, a, v, (double)f);
        break;
    }
    case MX_MOV_r: case MX_MOV_c: case MX_MOV_i:
        snprintf(extra, sizeof extra, "%s, %s", d, b);
        break;
    case MX_LDC:
        snprintf(extra, sizeof extra, "%s, c[0x%X][%s + 0x%X] size %u", d, mx_bits(i, 36, 5), a, (uint32_t)sx(mx_bits(i, 20, 16), 16),
                 mx_bits(i, 48, 3));
        break;
    case MX_S2R:
        snprintf(extra, sizeof extra, "%s, SR 0x%X", d, mx_bits(i, 20, 8));
        break;
    case MX_BRA: case MX_SSY: case MX_PBK: case MX_CAL: case MX_PCNT:
        snprintf(extra, sizeof extra, "-> 0x%04zX", (size_t)((int64_t)index * 8 + 8 + sx(mx_bits(i, 20, 24), 24)));
        break;
    case MX_TEX: case MX_TEX_B: case MX_TLD: case MX_TLD_B: case MX_TLD4: case MX_TLD4_B: case MX_TXQ: case MX_TXQ_B:
    case MX_TMML: case MX_TMML_B: case MX_TXD: case MX_TXD_B:
        snprintf(extra, sizeof extra, "%s, %s, %s, type %u%s mask 0x%X tid 0x%X", d, a, b, mx_bits(i, 29, 2),
                 mx_bit(i, 28) ? " array" : "", mx_bits(i, 31, 4), mx_bits(i, 36, 13));
        break;
    case MX_TEXS: case MX_TLDS: case MX_TLD4S:
        snprintf(extra, sizeof extra, "%s, %s, %s, R%u (second) tid 0x%X type/mode 0x%X", d, a, b, mx_bits(i, 28, 8), mx_bits(i, 36, 13),
                 mx_bits(i, 53, 4));
        break;
    case MX_FSETP_r: case MX_FSETP_c: case MX_FSETP_i: case MX_ISETP_r: case MX_ISETP_c: case MX_ISETP_i: {
        char p1[8], p2[8], pc[8];
        pred(p1, sizeof p1, mx_bits(i, 3, 3), false);
        pred(p2, sizeof p2, mx_bits(i, 0, 3), false);
        pred(pc, sizeof pc, mx_bits(i, 39, 3), mx_bit(i, 42));
        snprintf(extra, sizeof extra, "%s, %s = %s cmp%u %s, op%u %s", p1, p2, a, mx_bits(i, op <= MX_FSETP_i && op >= MX_FSETP_r ? 48 : 49, op <= MX_FSETP_i && op >= MX_FSETP_r ? 4 : 3),
                 b, mx_bits(i, 45, 2), pc);
        break;
    }
    case MX_FFMA_r: case MX_FFMA_rc: case MX_FFMA_cr: case MX_FFMA_i:
        if (op == MX_FFMA_rc) snprintf(extra, sizeof extra, "%s, %s, %s, c[0x%X][0x%X]", d, a, c, mx_bits(i, 34, 5), mx_bits(i, 20, 14) * 4);
        else snprintf(extra, sizeof extra, "%s, %s, %s, %s", d, a, b, c);
        break;
    default:
        snprintf(extra, sizeof extra, "%s, %s, %s", d, a, b);
        break;
    }
    snprintf(out, cap, "%04zX  %016llX  %s%-10s %s", index * 8, (unsigned long long)i, g, name, extra);
}
