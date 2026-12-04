/* The recompiler against the interpreter: thousands of random instructions (of every kind the code
   generator turns into C, and raw random words) are generated into a module, built with the real
   penguin-tcc and loaded; each runs from the same random state through the interpreter alone and
   through a32_run with the native code on. Registers, flags, pc, step counts, stops and the data
   they touch must come out the same. No game data. */
#include "test.h"

#include "core/fs.h"
#include "cpu/a32.h"
#include "hos/memory.h"
#include "recomp/codegen.h"
#include "recomp/recomp.h"
#include "recomp/tcc_build.h"

#include <stdint.h>

#define CODE 0x00100000u
#define DATA 0x00200000u
#define DATA_SIZE 0x2000u
#define TESTS 8000
#define RUN 3                /* random instructions per case */
#define STRIDE (4 * RUN + 8)   /* the instructions, then two SVCs that end the case */

static uint64_t rng = 0x9E3779B97F4A7C15ull;
static uint32_t rnd(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return (uint32_t)(rng >> 16);
}

static uint32_t cond(void) { return (rnd() % 4) ? 0xEu : rnd() % 15; }

/* One instruction of a weighted kind; addresses its loads and stores use point into DATA mostly. */
/* PEN_TEST_ONLY_VFP=1 (by hand, not in ctest): VFP arithmetic only, with many NaNs and infinities.
   Expect a rare difference there: a NaN's payload (allowed to differ) read back as half of a double.
   PEN_TEST_ONLY_NEON=1: NEON only. PEN_TEST_ANY=1: raw random words only (every encoding, the
   undefined ones too). PEN_TEST_SEED=<number>: another random sequence. */
static int only_vfp, only_neon, only_any;

static uint32_t gen(void)
{
    uint32_t k = only_vfp ? 98 : only_neon ? 122 : only_any ? 999 : rnd() % 170, c = cond() << 28;
    if (k < 30) {   /* data processing, immediate or register (any shift) */
        uint32_t i = c | (rnd() & 0x03FFFFFF);
        if (rnd() & 1) i = (i & ~0x0E000000u) | 0x02000000u;              /* immediate */
        else { i &= ~0x0E000090u; if (rnd() & 1) i |= 0x10u; }            /* register, shifted by an immediate or by a register */
        if (!(rnd() % 3)) i = (i & ~(15u << 12)) | (rnd() % 15) << 12;    /* mostly not to the pc */
        return i;
    }
    if (k < 55) {   /* LDR STR LDRB STRB, immediate or register offset */
        uint32_t i = c | 0x04000000u | (rnd() & 0x01FF0000) | (rnd() % 16) << 12;
        if (rnd() & 1) i |= rnd() & 0x3F;                                  /* small immediate */
        else i |= 0x02000000u | (rnd() & 0x0F60) | (rnd() % 16);          /* register, shifted */
        return i;
    }
    if (k < 65) {   /* LDRH STRH LDRSB LDRSH LDRD STRD */
        uint32_t op2 = 1 + rnd() % 3;
        uint32_t i = c | (rnd() & 0x01B00000) | (rnd() % 16) << 16 | (rnd() % 16) << 12 | 0x90 | op2 << 5;
        if (rnd() & 1) i |= 1u << 22 | (rnd() & 0xF0F & 0x30F);
        else i |= rnd() % 16;
        return i;
    }
    if (k < 75) {   /* LDM STM */
        uint32_t i = c | 0x08000000u | (rnd() & 0x01BF0000) | (rnd() & 0xFFFF);
        if (!(rnd() % 4)) i &= ~0x8000u;
        return i;
    }
    if (k < 80) {   /* multiplies */
        uint32_t op = rnd() % 8;
        return c | op << 21 | (rnd() & 1) << 20 | (rnd() % 15) << 16 | (rnd() % 15) << 12 | (rnd() % 15) << 8 | 0x90 | (rnd() % 15);
    }
    if (k < 85) return c | 0x0A000000u | (rnd() & 1) << 24;                /* B / BL to the next SVC */
    if (k < 90) return c | ((rnd() & 1) ? 0x012FFF10u : 0x012FFF30u) | (rnd() % 16);   /* BX / BLX register */
    if (k < 92) return c | 0x03000000u | (rnd() & 1) << 22 | (rnd() & 0x000FFFFF);       /* MOVW / MOVT */
    if (k < 97) {   /* SXTB SXTH UXTB UXTH (and the accumulating forms), sometimes the 16-bit pairs */
        static const uint32_t ops[6] = {0x0A, 0x0B, 0x0E, 0x0F, 0x08, 0x0C};
        return c | 0x06000070u | ops[rnd() % 6] << 20 | (rnd() % 16) << 16 | (rnd() % 16) << 12 | (rnd() % 4) << 10 | (rnd() % 16);
    }
    if (k < 99) {   /* VFP moves and memory access */
        uint32_t cp = 10 + (rnd() & 1), kind = (only_vfp || rnd() % 2) ? 6 : rnd() % 7, rn = rnd() % 16;
        switch (kind) {
        case 0: return c | 0x0D000000u | (rnd() & 0x00F0F0FF & 0x00B0F01F) | (rnd() & 1) << 23 | rn << 16 | cp << 8;            /* VLDR VSTR */
        case 1: {                                                                                                               /* VLDM VSTM */
            uint32_t pu = (rnd() & 1) ? 0x01 : 0x02;   /* P=0 U=1, or P=1 U=0 */
            uint32_t count = 1 + rnd() % 4, imm8 = cp == 11 ? count * 2 : count;
            return c | 0x0C000000u | pu << 23 | (rnd() & 1) << 21 | (rnd() & 1) << 20 | (rnd() & 1) << 22 | rn << 16 | (rnd() % 8) << 12 | cp << 8 | imm8;
        }
        case 2: return c | 0x0C400000u | (rnd() & 1) << 20 | (rnd() % 16) << 16 | (rnd() % 16) << 12 | cp << 8 | (rnd() & 0x2F);   /* VMOV two core */
        case 3: return c | 0x0E000A10u | (rnd() & 1) << 20 | (rnd() % 16) << 16 | (rnd() % 16) << 12 | (rnd() & 1) << 7;       /* VMOV core<->single */
        case 4: return c | 0x0EB00A40u | (rnd() & 1) << 22 | (rnd() % 16) << 12 | (cp & 1) << 8 | (rnd() & 1) << 5 | (rnd() % 16);   /* VMOV register */
        case 5: return c | 0x0EF1FA10u;                                                                                          /* VMRS APSR_nzcv */
        default: {                                                                                                               /* VFP arithmetic */
            static const uint32_t ops[] = {0x0E000A00, 0x0E000A40, 0x0E100A00, 0x0E100A40, 0x0E200A00, 0x0E200A40, 0x0E300A00,
                                           0x0E300A40, 0x0E800A00, 0x0EB00AC0, 0x0EB10A40, 0x0EB40A40, 0x0EB40AC0, 0x0EB50A40,
                                           /* VFNMS VFNMA VFMA VFMS, VSQRT, VCVT: single <-> double, from and to integers, VCVTR */
                                           0x0E900A00, 0x0E900A40, 0x0EA00A00, 0x0EA00A40, 0x0EB10AC0, 0x0EB70AC0, 0x0EB80A40,
                                           0x0EB80AC0, 0x0EBC0AC0, 0x0EBD0AC0, 0x0EBC0A40, 0x0EBD0A40,
                                           /* VRINTR VRINTZ VRINTX */
                                           0x0EB60A40, 0x0EB60AC0, 0x0EB70A40,
                                           /* VMOV immediate (bits 19-16 random below) */
                                           0x0EB00A00, 0x0EB50A00, 0x0EBF0A00};
            uint32_t op = ops[rnd() % (sizeof ops / sizeof *ops)];
            uint32_t w = c | op | (cp & 1) << 8 | (rnd() & 1) << 22 | (rnd() % 16) << 12 | (rnd() & 1) << 5 | (rnd() % 16);
            if ((op & 0x00B00000) != 0x00B00000) w |= (rnd() % 16) << 16 | (rnd() & 1) << 7;   /* arithmetic: random Vn */
            return w;
        }
        }
    }
    if (k < 104) {   /* LDREX STREX (every size), LDAEX STLEX, LDA STL */
        static const uint32_t kinds[3] = {0xC, 0xE, 0xF};   /* bits 11-8 */
        uint32_t l = rnd() & 1, sz = rnd() % 4, rt = rnd() % 15;
        if (sz == 1) rt &= ~1u;
        return c | 0x01800090u | sz << 21 | l << 20 | (rnd() % 16) << 16 | rt << 12 | kinds[rnd() % 3] << 8 | (l ? 0xFu : (rnd() % 15) & (sz == 1 ? ~1u : ~0u));
    }
    if (k < 106) {   /* barriers, CLREX, PLD */
        static const uint32_t ops[5] = {0xF57FF01F, 0xF57FF04F, 0xF57FF05F, 0xF57FF06F, 0xF5D0F000};
        uint32_t op = ops[rnd() % 5];
        return op == 0xF5D0F000 ? op | (rnd() % 16) << 16 | (rnd() & 0xFFF) : op;
    }
    if (k < 112) {   /* CLZ, halfword multiplies, REV REV16 REVSH, SDIV UDIV, SMMUL SMMLA SMMLS, BFC BFI SBFX UBFX */
        uint32_t r0 = rnd() % 16 == 0 ? 15 : rnd() % 15, r1 = rnd() % 15, r2 = rnd() % 15, r3 = rnd() % 16;
        uint32_t lsb = rnd() % 32, w = rnd() % 32;
        switch (rnd() % 8) {
        case 0: return c | 0x016F0F10u | r0 << 12 | r1;
        case 1: return c | 0x01000080u | (rnd() % 4) << 21 | r0 << 16 | r3 << 12 | r1 << 8 | (rnd() % 4) << 5 | r2;
        case 2: { static const uint32_t ops[3] = {0x06BF0F30u, 0x06BF0FB0u, 0x06FF0FB0u}; return c | ops[rnd() % 3] | r0 << 12 | r1; }
        case 3: return c | ((rnd() & 1) ? 0x0710F010u : 0x0730F010u) | r0 << 16 | r1 << 8 | r2;
        case 4: { static const uint32_t op2[4] = {0, 1, 6, 7}; return c | 0x07500010u | r0 << 16 | r3 << 12 | r1 << 8 | op2[rnd() % 4] << 5 | r2; }
        case 5: return c | 0x07C00010u | w << 16 | r0 << 12 | lsb << 7 | ((rnd() & 1) ? 15u : r1);   /* BFC (Rn 15) / BFI */
        default: return c | 0x07A00050u | (rnd() & 1) << 22 | (rnd() % 8 ? w % (32 - (lsb < 31 ? lsb : 0)) : w) << 16 | r0 << 12 | lsb << 7 | r1;
        }
    }
    if (k < 122) {   /* RBIT, CP15 (thread registers, CNTFRQ, counter), VMOV scalar, ARMv8 VFP, NEON immediates, VLD1 / VST1 */
        uint32_t rt = rnd() % 15, rt2 = rnd() % 15, dp = rnd() & 1;
        uint32_t vfp = (rnd() & 1) << 22 | (rnd() % 16) << 16 | (rnd() % 16) << 12 | dp << 8 | (rnd() & 1) << 7 | (rnd() & 1) << 5 | (rnd() % 16);
        switch (rnd() % 10) {
        case 0: return c | 0x06FF0F30u | rt << 12 | (rnd() % 16);
        case 1: { static const uint32_t ops[4] = {0x0E1D0F70u, 0x0E1D0F50u, 0x0E0D0F50u, 0x0E1E0F10u}; return c | ops[rnd() % 4] | rt << 12; }
        case 2: return c | 0x0C500F0Eu | (rnd() & 1) << 4 | rt2 << 16 | rt << 12;
        case 3: return c | 0x0E000B10u | (rnd() & 0x00EF0060u) | rt << 12 | (rnd() & 1) << 7;
        case 4: return 0xFE000A00u | (rnd() % 4) << 20 | vfp;                                   /* VSEL */
        case 5: return 0xFE800A00u | (rnd() & 1) << 6 | (vfp & ~0x40u);                         /* VMAXNM / VMINNM */
        case 6: return 0xFEB80A40u | (rnd() % 4) << 16 | (vfp & 0x0040F1AFu & ~0x80u);          /* VRINTA/N/P/M */
        case 7: return 0xFEBC0A40u | (rnd() % 4) << 16 | (vfp & 0x0040F1AFu);                   /* VCVTA/N/P/M (bit 7: signed) */
        case 8: return 0xF2800010u | (rnd() & 0x01470F6Fu) | (rnd() % 16) << 12;                 /* VMOV VMVN VORR VBIC immediate */
        default: {                                                                               /* VLD1 / VST1, 1-4 registers */
            static const uint32_t types[4] = {7, 10, 6, 2}, rms[4] = {15, 13, 15, 0};
            uint32_t rm = rms[rnd() % 4];
            if (!rm) rm = rnd() % 13;
            return 0xF4000000u | (rnd() & 1) << 22 | (rnd() & 1) << 21 | (rnd() % 15) << 16 | (rnd() % 16) << 12 |
                   types[rnd() % 4] << 8 | (rnd() % 4) << 6 | (rnd() % 4) << 4 | rm;
        }
        }
    }
    if (k < 148) {   /* NEON: data processing of every kind, and element and structure loads and stores */
        uint32_t vd = (rnd() & 1) << 22 | (rnd() % 16) << 12;
        switch (rnd() % 8) {
        case 0: return 0xF3B00000u | (rnd() & 0x004FF7EFu);   /* two registers, miscellaneous */
        case 1: return 0xF3B00800u | (rnd() & 0x004FF3EFu);   /* VTBL / VTBX */
        case 2: return 0xF3B00C00u | (rnd() & 0x004FF06Fu);   /* VDUP (scalar) */
        case 3: return 0xF2B00000u | (rnd() & 0x004FFFEFu);   /* VEXT */
        case 4: case 5: {                                      /* loads and stores: base mostly in DATA */
            static const uint32_t rms[4] = {15, 13, 15, 0};
            uint32_t rm = rms[rnd() % 4];
            if (!rm) rm = rnd() % 13;
            return 0xF4000000u | (rnd() & 1) << 23 | (rnd() & 1) << 21 | (rnd() % 15) << 16 | vd | (rnd() & 0xFF) << 4 | rm;
        }
        default: return 0xF2000000u | (rnd() & 0x01FFFFFFu);   /* any data processing */
        }
    }
    return rnd();   /* anything at all */
}

/* A STREX of the same size and base for a LDREX-family load, so the stores also succeed. */
static uint32_t matching_store(uint32_t load)
{
    uint32_t sz = (load >> 21) & 3, t = (rnd() % 15) & (sz == 1 ? ~1u : ~0u);
    return (load & 0xFFFF0F00u & ~(1u << 20)) | 0x90u | (rnd() % 15) << 12 | t;
}

static void random_state(a32_cpu *c, uint32_t pc)
{
    a32_reset(c);
    for (int r = 0; r < 15; r++)
        c->r[r] = (rnd() % 3) ? DATA + 0x400 + (rnd() % 0x1000 & ~3u) + ((rnd() % 8) ? 0 : rnd() % 4) : rnd();
    c->n = rnd() & 1;
    c->z = rnd() & 1;
    c->c = rnd() & 1;
    c->v = rnd() & 1;
    c->q = rnd() & 1;
    c->ge = rnd() & 15;
    for (int k = 0; k < 64; k++) {
        c->vfp.s[k] = rnd() ^ rnd() << 16;
        if (rnd() % (only_vfp ? 4 : 16) == 0)   /* NaNs (quiet and signalling, either sign) and infinities */
            c->vfp.s[k] = (rnd() & 0x80000000u) | 0x7F800000u | ((rnd() & 1) ? (rnd() & 0x7FFFFF) : 0);
        else if (rnd() % 32 == 0)
            c->vfp.s[k] &= 0x80000000u;   /* zero, either sign */
    }
    c->fn = rnd() & 1;
    c->fz = rnd() & 1;
    c->fc = rnd() & 1;
    c->fv = rnd() & 1;
    c->pc = pc;
    c->r[15] = pc;
}

/* VFP registers match, NaNs aside: which NaN comes out of arithmetic on NaNs (payload, sign, quiet
   bit) depends on the operand order each C compiler picks (the interpreter is built by MSVC or GCC,
   the modules by TinyCC); neither is the hardware's NaN anyway, and games don't look inside NaNs.
   A NaN must stay a NaN. Singles compare as singles; a double NaN is recognised by its high word. */
static int single_nan(uint32_t v) { return (v & 0x7F800000u) == 0x7F800000u && (v & 0x7FFFFFu); }
static int double_nan(uint32_t hi, uint32_t lo) { return (hi & 0x7FF00000u) == 0x7FF00000u && ((hi & 0xFFFFFu) || lo); }

static int vfp_same(const a32_cpu *a, const a32_cpu *b)
{
    for (int r = 0; r < 64; r++) {
        uint32_t x = a->vfp.s[r], y = b->vfp.s[r];
        if (x == y) continue;
        if (single_nan(x) && single_nan(y)) continue;
        if (!(r & 1) && double_nan(a->vfp.s[r + 1], x) && double_nan(b->vfp.s[r + 1], y)) continue;   /* low word of a double NaN */
        if ((r & 1) && double_nan(x, a->vfp.s[r - 1]) && double_nan(y, b->vfp.s[r - 1])) continue;
        return 0;
    }
    return 1;
}

static int compare(int k, uint32_t ins, a32_stop sa, const a32_cpu *a, a32_stop sb, const a32_cpu *b,
                   const uint8_t *da, const uint8_t *db)
{
    char why[128] = "";
    int neon = 0, vfp = 0;
    for (uint32_t r = 0; r < RUN; r++) {
        uint32_t w = mem_rd32(CODE + (uint32_t)k * STRIDE + 4 * r);
        if ((w & 0xFE000000u) == 0xF2000000u || (w & 0xFF100000u) == 0xF4000000u) neon = 1;
        if ((w >> 28) != 15 && (w & 0x0F000E10u) == 0x0E000A00u) vfp = 1;
    }
    if (sa != sb) snprintf(why, sizeof why, "stop %d vs %d", sa, sb);
    else if (a->pc != b->pc) snprintf(why, sizeof why, "pc %08X vs %08X", a->pc, b->pc);
    else if (a->steps != b->steps) snprintf(why, sizeof why, "steps %llu vs %llu", (unsigned long long)a->steps, (unsigned long long)b->steps);
    else if (a->n != b->n || a->z != b->z || a->c != b->c || a->v != b->v || a->q != b->q || a->ge != b->ge || a->thumb != b->thumb)
        snprintf(why, sizeof why, "flags %d%d%d%d vs %d%d%d%d", a->n, a->z, a->c, a->v, b->n, b->z, b->c, b->v);
    else if (sa == A32_FAULT && a->fault_addr != b->fault_addr) snprintf(why, sizeof why, "fault %08X vs %08X", a->fault_addr, b->fault_addr);
    else if (sa != A32_OK && a->stop_insn != b->stop_insn) snprintf(why, sizeof why, "stop_insn %08X vs %08X", a->stop_insn, b->stop_insn);
    else if (memcmp(da, db, DATA_SIZE) != 0) snprintf(why, sizeof why, "memory differs");
    else if (a->excl_valid != b->excl_valid || (a->excl_valid && (a->excl_addr != b->excl_addr || a->excl_val != b->excl_val)))
        snprintf(why, sizeof why, "reservation %d %08X vs %d %08X", a->excl_valid, a->excl_addr, b->excl_valid, b->excl_addr);
    else if ((neon && !vfp ? memcmp(&a->vfp, &b->vfp, sizeof a->vfp) != 0 : !vfp_same(a, b)) || a->fpscr != b->fpscr) {
        int r = 0;
        while (r < 63 && a->vfp.s[r] == b->vfp.s[r]) r++;
        snprintf(why, sizeof why, "s%d %08X vs %08X (in %08X %08X %08X)", r, a->vfp.s[r], b->vfp.s[r],
                 mem_rd32(CODE + (uint32_t)k * STRIDE), mem_rd32(CODE + (uint32_t)k * STRIDE + 4), mem_rd32(CODE + (uint32_t)k * STRIDE + 8));
    }
    else
        for (int r = 0; r < 16; r++)
            if (a->r[r] != b->r[r]) { snprintf(why, sizeof why, "r%d %08X vs %08X", r, a->r[r], b->r[r]); break; }
    if (why[0]) {
        fprintf(stderr, "test %d, instruction %08X: %s (interpreter vs recompiled)\n", k, ins, why);
        return 1;
    }
    return 0;
}

int main(void)
{
    static uint32_t entries[TESTS], words[TESTS];
    static uint8_t data0[DATA_SIZE], da[DATA_SIZE], db[DATA_SIZE];
    char dir[PEN_PATH_MAX], lib[PEN_PATH_MAX], log[PEN_PATH_MAX], msg[256], **files = NULL;
    cg_module m;
    cg_stats st;
    int failures = 0, shown = 0;
    a32_native_fn (*native)(uint32_t);

    only_vfp = getenv("PEN_TEST_ONLY_VFP") != NULL;
    only_neon = getenv("PEN_TEST_ONLY_NEON") != NULL;
    only_any = getenv("PEN_TEST_ANY") != NULL;
    if (getenv("PEN_TEST_SEED")) rng ^= strtoull(getenv("PEN_TEST_SEED"), NULL, 10) * 0x2545F4914F6CDD1Dull;
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    if (!mem_init() || !mem_map(CODE, 0x40000, MEM_R | MEM_X, MS_CODE) || !mem_map(DATA, DATA_SIZE, MEM_R | MEM_W, MS_NORMAL)) {
        fprintf(stderr, "can't set up guest memory\n");
        return 1;
    }
    for (int k = 0; k < TESTS; k++) {
        uint32_t a = CODE + (uint32_t)k * STRIDE;
        words[k] = gen();
        entries[k] = a;
        mem_wr32(a, words[k]);
        for (uint32_t r = 1; r < RUN; r++) mem_wr32(a + 4 * r, gen());   /* a run: counts kept in batches */
        if ((words[k] & 0x0F9000F0u) == 0x01900090u && ((words[k] >> 8) & 3) >= 2 && (rnd() & 1))
            mem_wr32(a + 4, matching_store(words[k]));   /* LDREX then STREX: the swap can succeed */
        mem_wr32(a + 4 * RUN, 0xEF000000u);   /* SVC #0 */
        mem_wr32(a + 4 * RUN + 4, 0xEF000000u);
    }
    for (uint32_t k = 0; k < DATA_SIZE; k++) data0[k] = (uint8_t)rnd();

    /* generate, build with penguin-tcc, load */
    memset(&m, 0, sizeof m);
    m.name = "t";
    m.build_id = "test";
    m.text = CODE;
    m.text_size = TESTS * STRIDE;
    m.entries = entries;
    m.nentries = TESTS;
    if (!fs_exe_dir(dir) || !fs_join(lib, dir, "recomp_test")) return 1;
    snprintf(dir, sizeof dir, "%s", lib);
    if (!cg_generate(&m, dir, &files, &st, msg, sizeof msg)) {
        fprintf(stderr, "generate: %s\n", msg);
        return 1;
    }
    printf("generated %d functions, %llu instructions, %llu native\n", st.functions, (unsigned long long)st.instructions,
           (unsigned long long)st.native);
    if (!fs_join(lib, dir, "t" ".dll") || !fs_join(log, dir, "build.log")) return 1;
#ifndef _WIN32
    fs_join(lib, dir, "t.so");
#endif
    CHECK(tcc_build_module((const char *const *)files, st.files, lib, dir, log, msg, sizeof msg));
    if (g_failures) {
        fprintf(stderr, "build: %s\n", msg);
        return 1;
    }
    CHECK(recomp_load_file(lib, "t", "test"));
    native = a32_native_lookup;
    CHECK(native != NULL);
    if (!native) return 1;
    for (int k = 0; k < st.files; k++) free(files[k]);
    free(files);

    /* each instruction both ways */
    for (int k = 0; k < TESTS; k++) {
        a32_cpu a, b;
        a32_stop sa, sb;
        if (getenv("PEN_TEST_TRACE")) printf("case %d: %08X %08X %08X\n", k, mem_rd32(entries[k]), mem_rd32(entries[k] + 4), mem_rd32(entries[k] + 8));
        random_state(&a, entries[k]);
        if (rnd() % 4 == 0) {   /* sometimes a reservation is already held */
            a.excl_valid = true;
            a.excl_addr = a.r[rnd() % 15];
            a.excl_val = rnd();
        }
        b = a;
        memcpy(g_mem + DATA, data0, DATA_SIZE);
        a32_native_lookup = NULL;
        sa = a32_run(&a, 64);
        memcpy(da, g_mem + DATA, DATA_SIZE);
        memcpy(g_mem + DATA, data0, DATA_SIZE);
        a32_native_lookup = native;
        sb = a32_run(&b, 64);
        memcpy(db, g_mem + DATA, DATA_SIZE);
        if (compare(k, words[k], sa, &a, sb, &b, da, db)) {
            failures++;
            if (++shown >= 25) break;
        }
    }
    CHECK(failures == 0);
    printf("%d instructions compared, %d differ\n", TESTS, failures);
    TEST_DONE();
}
