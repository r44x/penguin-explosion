/* A32 interpreter tests: small hand-assembled programs (encodings from the ARM reference),
   run until their closing SVC, then registers and memory are checked. */
#include "test.h"

#include "cpu/a32.h"
#include "hos/memory.h"

#include <math.h>

#define CODE 0x10000u
#define DATA 0x20000u
#define STACK_TOP 0x22000u

static a32_cpu cpu;

/* Loads the program, appends "svc #0", runs it. Returns how it stopped. */
static a32_stop run(const uint32_t *code, size_t n)
{
    memset(mem_ptr(CODE), 0, MEM_PAGE);
    memcpy(mem_ptr(CODE), code, n * 4);
    mem_wr32(CODE + (uint32_t)n * 4, 0xEF000000);
    a32_reset(&cpu);
    cpu.pc = CODE;
    cpu.r[13] = STACK_TOP;
    return a32_run(&cpu, 100000);
}

static void test_alu(void)
{
    static const uint32_t p[] = {
        0xE3A00005,   /* mov r0, #5 */
        0xE2901003,   /* adds r1, r0, #3 */
        0xE2502005,   /* subs r2, r0, #5 -> Z, C */
        0x03A03001,   /* moveq r3, #1 */
        0x13A04001,   /* movne r4, #1 (skipped) */
        0xE3E05000,   /* mvn r5, #0 */
        0xE2956001,   /* adds r6, r5, #1 -> 0, C, Z */
        0xE3A07102,   /* mov r7, #0x80000000 */
        0xE2578001,   /* subs r8, r7, #1 -> V */
    };
    CHECK(run(p, sizeof p / 4) == A32_SVC);
    CHECK(cpu.r[1] == 8 && cpu.r[2] == 0 && cpu.r[3] == 1 && cpu.r[4] == 0);
    CHECK(cpu.r[5] == 0xFFFFFFFF && cpu.r[6] == 0);
    CHECK(cpu.r[8] == 0x7FFFFFFF && cpu.v == 1 && cpu.c == 1 && cpu.n == 0 && cpu.z == 0);
}

static void test_shifts(void)
{
    static const uint32_t p[] = {
        0xE3A00081,   /* mov r0, #0x81 */
        0xE1A01200,   /* mov r1, r0, lsl #4 */
        0xE1B020A0,   /* movs r2, r0, lsr #1 -> C = 1 */
        0xE3E04000,   /* mvn r4, #0 */
        0xE1A03244,   /* mov r3, r4, asr #4 */
        0xE1A05460,   /* mov r5, r0, ror #8 */
        0xE3A06004,   /* mov r6, #4 */
        0xE1A07610,   /* mov r7, r0, lsl r6 */
        0xE1A08060,   /* mov r8, r0, rrx */
    };
    CHECK(run(p, sizeof p / 4) == A32_SVC);
    CHECK(cpu.r[1] == 0x810 && cpu.r[2] == 0x40 && cpu.r[3] == 0xFFFFFFFF);
    CHECK(cpu.r[5] == 0x81000000 && cpu.r[7] == 0x810 && cpu.r[8] == 0x80000040);
}

static void test_load_store(void)
{
    static const uint32_t p[] = {
        0xE3A00802,   /* mov r0, #0x20000 */
        0xE3051678,   /* movw r1, #0x5678 */
        0xE3411234,   /* movt r1, #0x1234 */
        0xE5801000,   /* str r1, [r0] */
        0xE5D02001,   /* ldrb r2, [r0, #1] */
        0xE1D030B2,   /* ldrh r3, [r0, #2] */
        0xE3E05000,   /* mvn r5, #0 */
        0xE5C05004,   /* strb r5, [r0, #4] */
        0xE1D040D4,   /* ldrsb r4, [r0, #4] */
        0xE5A01008,   /* str r1, [r0, #8]! */
        0xE4106008,   /* ldr r6, [r0], #-8 */
        0xE1C080D0,   /* ldrd r8, r9, [r0] */
        0xE3A0DA21,   /* mov sp, #0x21000 */
        0xE92D0006,   /* push {r1, r2} */
        0xE8BD0C00,   /* pop {r10, r11} */
    };
    memset(mem_ptr(DATA), 0, 0x20);
    CHECK(run(p, sizeof p / 4) == A32_SVC);
    CHECK(cpu.r[2] == 0x56 && cpu.r[3] == 0x1234 && cpu.r[4] == 0xFFFFFFFF);
    CHECK(cpu.r[0] == DATA && cpu.r[6] == 0x12345678 && mem_rd32(DATA + 8) == 0x12345678);
    CHECK(cpu.r[8] == 0x12345678 && cpu.r[9] == 0xFF);
    CHECK(cpu.r[10] == 0x12345678 && cpu.r[11] == 0x56 && cpu.r[13] == 0x21000);
}

static void test_multiply(void)
{
    static const uint32_t p[] = {
        0xE3A00007,   /* mov r0, #7 */
        0xE3A01006,   /* mov r1, #6 */
        0xE0020190,   /* mul r2, r0, r1 */
        0xE0232190,   /* mla r3, r0, r1, r2 */
        0xE3E04000,   /* mvn r4, #0 */
        0xE0865494,   /* umull r5, r6, r4, r4 */
        0xE0C87094,   /* smull r7, r8, r4, r0 */
        0xE719F012,   /* sdiv r9, r2, r0 */
        0xE73AF114,   /* udiv r10, r4, r1 */
    };
    CHECK(run(p, sizeof p / 4) == A32_SVC);
    CHECK(cpu.r[2] == 42 && cpu.r[3] == 84);
    CHECK(cpu.r[5] == 1 && cpu.r[6] == 0xFFFFFFFE);
    CHECK(cpu.r[7] == 0xFFFFFFF9 && cpu.r[8] == 0xFFFFFFFF);
    CHECK(cpu.r[9] == 6 && cpu.r[10] == 0x2AAAAAAA);
}

static void test_bits(void)
{
    static const uint32_t p[] = {
        0xE30B0EEF,   /* movw r0, #0xBEEF */
        0xE34D0EAD,   /* movt r0, #0xDEAD */
        0xE7E71450,   /* ubfx r1, r0, #8, #8 */
        0xE7A72450,   /* sbfx r2, r0, #8, #8 */
        0xE3E03000,   /* mvn r3, #0 */
        0xE7CB321F,   /* bfc r3, #4, #8 */
        0xE7C33011,   /* bfi r3, r1, #0, #4 */
        0xE16F4F11,   /* clz r4, r1 */
        0xE6BF5F30,   /* rev r5, r0 */
        0xE6FF6F31,   /* rbit r6, r1 */
        0xE6EF7470,   /* uxtb r7, r0, ror #8 */
        0xE6BF8070,   /* sxth r8, r0 */
    };
    CHECK(run(p, sizeof p / 4) == A32_SVC);
    CHECK(cpu.r[0] == 0xDEADBEEF && cpu.r[1] == 0xBE && cpu.r[2] == 0xFFFFFFBE);
    CHECK(cpu.r[3] == 0xFFFFF00E && cpu.r[4] == 24 && cpu.r[5] == 0xEFBEADDE);
    CHECK(cpu.r[6] == 0x7D000000 && cpu.r[7] == 0xBE && cpu.r[8] == 0xFFFFBEEF);
}

static void test_branches(void)
{
    static const uint32_t p[] = {
        0xE3A00000,   /* 00 mov r0, #0 */
        0xE3A0100A,   /* 04 mov r1, #10 */
        0xE0800001,   /* 08 loop: add r0, r0, r1 */
        0xE2511001,   /* 0c subs r1, r1, #1 */
        0x1AFFFFFC,   /* 10 bne loop */
        0xEB000001,   /* 14 bl func */
        0xEF000000,   /* 18 svc #0 */
        0xE1A00000,   /* 1c nop */
        0xE3A02063,   /* 20 func: mov r2, #99 */
        0xE12FFF1E,   /* 24 bx lr */
    };
    CHECK(run(p, sizeof p / 4) == A32_SVC);
    CHECK(cpu.r[0] == 55 && cpu.r[2] == 99 && cpu.pc == CODE + 0x1C);
}

static void test_exclusive_and_simd_int(void)
{
    static const uint32_t p[] = {
        0xE3A00802,   /* mov r0, #0x20000 */
        0xE3A01005,   /* mov r1, #5 */
        0xE5801000,   /* str r1, [r0] */
        0xE1902F9F,   /* ldrex r2, [r0] */
        0xE2822001,   /* add r2, r2, #1 */
        0xE1803F92,   /* strex r3, r2, [r0] -> 0 */
        0xE5904000,   /* ldr r4, [r0] */
        0xE1805F92,   /* strex r5, r2, [r0] -> 1 (no reservation) */
        0xE30F6F01,   /* movw r6, #0xFF01 */
        0xE3007101,   /* movw r7, #0x0101 */
        0xE6568F97,   /* uadd8 r8, r6, r7 */
        0xE6869FB7,   /* sel r9, r6, r7 */
    };
    CHECK(run(p, sizeof p / 4) == A32_SVC);
    CHECK(cpu.r[3] == 0 && cpu.r[4] == 6 && cpu.r[5] == 1);
    CHECK(cpu.r[8] == 0x0002 && cpu.ge == 2 && cpu.r[9] == 0xFF01);
}

static void test_vfp(void)
{
    static const uint32_t p[] = {
        0xEEB70A00,   /* vmov.f32 s0, #1.0 */
        0xEEF00A00,   /* vmov.f32 s1, #2.0 */
        0xEE301A20,   /* vadd.f32 s2, s0, s1 */
        0xEEFD1AC1,   /* vcvt.s32.f32 s3, s2 */
        0xEE110A90,   /* vmov r0, s3 */
        0xEEB62B00,   /* vmov.f64 d2, #0.5 */
        0xEE223B02,   /* vmul.f64 d3, d2, d2 */
        0xEEB43B42,   /* vcmp.f64 d3, d2 */
        0xEEF1FA10,   /* vmrs APSR_nzcv, fpscr */
        0xE3A01000,   /* mov r1, #0 */
        0x43A01001,   /* movmi r1, #1 */
    };
    CHECK(run(p, sizeof p / 4) == A32_SVC);
    CHECK(cpu.vfp.f[2] == 3.0f && cpu.r[0] == 3);
    CHECK(cpu.vfp.df[3] == 0.25 && cpu.r[1] == 1);
}

static void test_neon(void)
{
    static const uint32_t p[] = {
        0xE3A00802,   /* mov r0, #0x20000 */
        0xF2C00050,   /* vmov.i32 q8, #0 */
        0xF2C02051,   /* vmov.i32 q9, #1 */
        0xF26008E2,   /* vadd.i32 q8, q8, q9 */
        0xE3A01007,   /* mov r1, #7 */
        0xEEA41B90,   /* vdup.32 q10, r1 */
        0xF4400A8F,   /* vst1.32 {d16, d17}, [r0] */
        0xF4200A8F,   /* vld1.32 {d0, d1}, [r0] */
        0xEC532B10,   /* vmov r2, r3, d0 */
    };
    CHECK(run(p, sizeof p / 4) == A32_SVC);
    CHECK(cpu.r[2] == 1 && cpu.r[3] == 1);
    CHECK(mem_rd32(DATA + 12) == 1 && cpu.vfp.d[1] == 0x0000000100000001ull);
    CHECK(cpu.vfp.d[20] == 0x0000000700000007ull && cpu.vfp.d[21] == 0x0000000700000007ull);
}

static void test_armv8(void)
{
    static const uint32_t p[] = {
        0xE3A00000,   /* mov r0, #0 */
        0xE3500000,   /* cmp r0, #0 -> Z */
        0xEEB70A00,   /* vmov.f32 s0, #1.0 */
        0xEEB01A00,   /* vmov.f32 s2, #2.0 */
        0xFE008A01,   /* vseleq.f32 s16, s0, s2 */
        0xEEFF2A08,   /* vmov.f32 s5, #-1.5 */
        0xFEBB2A62,   /* vrintm.f32 s4, s5 */
        0xFEBC3AE2,   /* vcvta.s32.f32 s6, s5 */
        0xEE131A10,   /* vmov r1, s6 */
        0xE3A02802,   /* mov r2, #0x20000 */
        0xE3A03009,   /* mov r3, #9 */
        0xE182FC93,   /* stl r3, [r2] */
        0xE1924C9F,   /* lda r4, [r2] */
    };
    CHECK(run(p, sizeof p / 4) == A32_SVC);
    CHECK(cpu.vfp.f[16] == 1.0f && cpu.vfp.f[4] == -2.0f && cpu.r[1] == 0xFFFFFFFE);
    CHECK(cpu.r[4] == 9);
}

/* ---- ARMv8 crypto: whole hashes and a whole block from the instructions alone, against the
   published values (FIPS 180-2's "abc", FIPS-197 appendix C.1). The adds between them are C. ---- */

static uint32_t qw(int q, int k) { return (uint32_t)(cpu.vfp.d[2 * q + k / 2] >> (32 * (k & 1))); }
static void set_q(int q, const uint32_t *w)
{
    cpu.vfp.d[2 * q] = w[0] | (uint64_t)w[1] << 32;
    cpu.vfp.d[2 * q + 1] = w[2] | (uint64_t)w[3] << 32;
}
static void get_q(int q, uint32_t *w) { for (int k = 0; k < 4; k++) w[k] = qw(q, k); }
/* three registers (Qd, Qn, Qm) or two (Qd, Qm), all below q8 */
static uint32_t enc3(uint32_t op, int qd, int qn, int qm) { return op | (uint32_t)(2 * qn) << 16 | (uint32_t)(2 * qd) << 12 | (uint32_t)(2 * qm); }
static uint32_t enc2(uint32_t op, int qd, int qm) { return op | (uint32_t)(2 * qd) << 12 | (uint32_t)(2 * qm); }
static int exec_ok(uint32_t ins) { return a32_exec(&cpu, ins) == A32_OK; }

/* one 64-byte block: "abc" padded */
static void abc_block(uint32_t *w)
{
    memset(w, 0, 64);
    w[0] = 0x61626380u;
    w[15] = 24;
}

static void test_sha256(void)
{
    static const uint32_t k[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    static const uint32_t h0[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    static const uint32_t want[8] = {0xba7816bf, 0x8f01cfea, 0x414140de, 0x5dae2223, 0xb00361a3, 0x96177a9c, 0xb410ff61, 0xf20015ad};
    uint32_t w[16], t[4];
    int ok = 1;
    a32_reset(&cpu);
    abc_block(w);
    set_q(0, h0);       /* q0 ABCD, q1 EFGH, q2..q5 the schedule */
    set_q(1, h0 + 4);
    for (int j = 0; j < 4; j++) set_q(2 + j, w + 4 * j);
    for (int g = 0; g < 16; g++) {
        int m = 2 + g % 4;
        get_q(m, t);
        for (int j = 0; j < 4; j++) t[j] += k[4 * g + j];
        set_q(6, t);                                        /* q6: W + K */
        cpu.vfp.d[14] = cpu.vfp.d[0]; cpu.vfp.d[15] = cpu.vfp.d[1];   /* q7: the old ABCD */
        ok &= exec_ok(enc3(0xF3000C40u, 0, 1, 6));          /* sha256h q0, q1, q6 */
        ok &= exec_ok(enc3(0xF3100C40u, 1, 7, 6));          /* sha256h2 q1, q7, q6 */
        if (g < 12) {
            ok &= exec_ok(enc2(0xF3BA03C0u, m, 2 + (g + 1) % 4));                   /* sha256su0 */
            ok &= exec_ok(enc3(0xF3200C40u, m, 2 + (g + 2) % 4, 2 + (g + 3) % 4));  /* sha256su1 */
        }
    }
    CHECK(ok);
    for (int j = 0; j < 8; j++) CHECK(qw(j / 4, j % 4) + h0[j] == want[j]);
}

static void test_sha1(void)
{
    static const uint32_t k[4] = {0x5a827999, 0x6ed9eba1, 0x8f1bbcdc, 0xca62c1d6};
    static const uint32_t h0[5] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0};
    static const uint32_t want[5] = {0xa9993e36, 0x4706816a, 0xba3e2571, 0x7850c26c, 0x9cd0d89d};
    static const uint32_t round_ops[4] = {0xF2000C40u, 0xF2100C40u, 0xF2200C40u, 0xF2100C40u};   /* c, p, m, p */
    uint32_t w[16], t[4], e[4] = {h0[4], 0, 0, 0};
    int ok = 1;
    a32_reset(&cpu);
    abc_block(w);
    set_q(0, h0);       /* q0 ABCD, q1 E (element 0), q2..q5 the schedule, q6 W + K, q7 the next E */
    set_q(1, e);
    for (int j = 0; j < 4; j++) set_q(2 + j, w + 4 * j);
    for (int g = 0; g < 20; g++) {
        int m = 2 + g % 4;
        get_q(m, t);
        for (int j = 0; j < 4; j++) t[j] += k[g / 5];
        set_q(6, t);
        ok &= exec_ok(enc2(0xF3B902C0u, 7, 0));                    /* sha1h q7, q0 */
        ok &= exec_ok(enc3(round_ops[g / 5], 0, 1, 6));             /* sha1c/p/m q0, q1, q6 */
        cpu.vfp.d[2] = cpu.vfp.d[14]; cpu.vfp.d[3] = cpu.vfp.d[15];
        if (g < 16) {
            ok &= exec_ok(enc3(0xF2300C40u, m, 2 + (g + 1) % 4, 2 + (g + 2) % 4));   /* sha1su0 */
            ok &= exec_ok(enc2(0xF3BA0380u, m, 2 + (g + 3) % 4));                    /* sha1su1 */
        }
    }
    CHECK(ok);
    for (int j = 0; j < 4; j++) CHECK(qw(0, j) + h0[j] == want[j]);
    CHECK(qw(1, 0) + h0[4] == want[4]);
}

/* bytes <-> q register (byte k of the block is byte k of the register) */
static void q_bytes(int q, const uint8_t *b)
{
    cpu.vfp.d[2 * q] = cpu.vfp.d[2 * q + 1] = 0;
    for (int k = 0; k < 16; k++) cpu.vfp.d[2 * q + k / 8] |= (uint64_t)b[k] << (8 * (k % 8));
}
static int q_is(int q, const uint8_t *b)
{
    for (int k = 0; k < 16; k++)
        if ((uint8_t)(cpu.vfp.d[2 * q + k / 8] >> (8 * (k % 8))) != b[k]) return 0;
    return 1;
}

static void test_aes(void)
{
    static const uint8_t key[16] = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f};
    static const uint8_t pt[16] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};
    static const uint8_t ct[16] = {0x69, 0xc4, 0xe0, 0xd8, 0x6a, 0x7b, 0x04, 0x30, 0xd8, 0xcd, 0xb7, 0x80, 0x70, 0xb4, 0xc5, 0x5a};
    uint8_t rk[11][16], ik[11][16], col[16];
    int ok = 1;
    a32_reset(&cpu);
    memcpy(rk[0], key, 16);
    for (int r = 1; r <= 10; r++) {   /* the key schedule; SubWord by AESE of the word in every column, key 0 */
        static const uint8_t rcon[10] = {0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1b, 0x36};
        uint8_t t[4] = {rk[r - 1][13], rk[r - 1][14], rk[r - 1][15], rk[r - 1][12]};   /* RotWord */
        for (int k = 0; k < 16; k++) col[k] = t[k % 4];
        q_bytes(0, col);
        cpu.vfp.d[2] = cpu.vfp.d[3] = 0;
        ok &= exec_ok(enc2(0xF3B00300u, 0, 1));   /* aese q0, q1 */
        for (int k = 0; k < 4; k++) t[k] = (uint8_t)(cpu.vfp.d[0] >> (8 * k));
        t[0] ^= rcon[r - 1];
        for (int k = 0; k < 16; k++) rk[r][k] = rk[r - 1][k] ^ (k < 4 ? t[k] : rk[r][k - 4]);
    }
    /* encrypt: aese + aesmc nine times, aese, the last key */
    q_bytes(0, pt);
    for (int r = 0; r < 10; r++) {
        q_bytes(1, rk[r]);
        ok &= exec_ok(enc2(0xF3B00300u, 0, 1));                 /* aese q0, q1 */
        if (r < 9) ok &= exec_ok(enc2(0xF3B00380u, 0, 0));      /* aesmc q0, q0 */
    }
    q_bytes(1, rk[10]);
    cpu.vfp.d[0] ^= cpu.vfp.d[2];
    cpu.vfp.d[1] ^= cpu.vfp.d[3];
    CHECK(q_is(0, ct));
    /* decrypt: the keys in reverse, InvMixColumns of the middle ones (aesimc) */
    for (int r = 1; r < 10; r++) {
        q_bytes(2, rk[r]);
        ok &= exec_ok(enc2(0xF3B003C0u, 2, 2));                 /* aesimc q2, q2 */
        for (int k = 0; k < 16; k++) ik[r][k] = (uint8_t)(cpu.vfp.d[4 + k / 8] >> (8 * (k % 8)));
    }
    memcpy(ik[10], rk[10], 16);
    q_bytes(0, ct);
    for (int r = 10; r >= 1; r--) {
        q_bytes(1, ik[r]);
        ok &= exec_ok(enc2(0xF3B00340u, 0, 1));                 /* aesd q0, q1 */
        if (r > 1) ok &= exec_ok(enc2(0xF3B003C0u, 0, 0));      /* aesimc q0, q0 */
    }
    q_bytes(1, rk[0]);
    cpu.vfp.d[0] ^= cpu.vfp.d[2];
    cpu.vfp.d[1] ^= cpu.vfp.d[3];
    CHECK(q_is(0, pt));
    CHECK(ok);
    /* not Q (SHA), odd registers (AES): undefined */
    CHECK(a32_exec(&cpu, 0xF3000C00u) == A32_UNDEF);
    CHECK(a32_exec(&cpu, 0xF3B01300u) == A32_UNDEF);
    CHECK(a32_exec(&cpu, 0xF3B00301u) == A32_UNDEF);
}

static void test_fault(void)
{
    static const uint32_t p[] = {
        0xE3A00000,   /* mov r0, #0 */
        0xE5901000,   /* ldr r1, [r0] -> unmapped */
    };
    CHECK(run(p, sizeof p / 4) == A32_FAULT);
    CHECK(cpu.fault_addr == 0 && cpu.pc == CODE + 4);
}

/* Deterministic mode's slices (a32_exact_slices): the budget ends only at a taken backward B/Bcc, where
   recompiled code checks it, so both stop at the same instruction. */
static void test_exact_slices(void)
{
    static const uint32_t p[] = {
        0xE3A00000,   /* mov r0, #0 */
        0xE3A0100A,   /* mov r1, #10 */
        0xE2800001,   /* loop: add r0, r0, #1 */
        0xE2511001,   /* subs r1, r1, #1 */
        0x1AFFFFFC,   /* bne loop */
    };
    a32_stop s;
    memset(mem_ptr(CODE), 0, MEM_PAGE);
    memcpy(mem_ptr(CODE), p, sizeof p);
    mem_wr32(CODE + (uint32_t)sizeof p, 0xEF000000);

    /* not exact: one instruction */
    a32_reset(&cpu);
    cpu.pc = CODE;
    CHECK(a32_run(&cpu, 1) == A32_OK && cpu.steps == 1 && cpu.pc == CODE + 4);

    /* exact: on to the first taken backward branch (5 instructions), then each turn of the loop */
    a32_exact_slices = true;
    a32_reset(&cpu);
    cpu.pc = CODE;
    CHECK(a32_run(&cpu, 1) == A32_OK && cpu.steps == 5 && cpu.pc == CODE + 8 && cpu.at_check);
    CHECK(a32_run(&cpu, 2) == A32_OK && cpu.steps == 8 && cpu.r[0] == 2);
    /* the last turn falls through: no check point left, so it runs to the SVC */
    s = a32_run(&cpu, 1000);
    CHECK(s == A32_SVC && cpu.r[0] == 10 && cpu.steps == 2 + 3 * 10 + 1);
    a32_exact_slices = false;
}

int main(void)
{
    if (!mem_init() || !mem_map(CODE, MEM_PAGE, MEM_R | MEM_X, MS_CODE) ||
        !mem_map(DATA, 0x2000, MEM_R | MEM_W, MS_NORMAL)) {
        fprintf(stderr, "can't map test memory\n");
        return 1;
    }
    test_alu();
    test_shifts();
    test_load_store();
    test_multiply();
    test_bits();
    test_branches();
    test_exclusive_and_simd_int();
    test_vfp();
    test_neon();
    test_armv8();
    test_sha256();
    test_sha1();
    test_aes();
    test_fault();
    test_exact_slices();
    mem_shutdown();
    TEST_DONE();
}
