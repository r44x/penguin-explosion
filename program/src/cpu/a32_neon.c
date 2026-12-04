/* NEON (Advanced SIMD) for the A32 interpreter: data processing (0xF2/0xF3) and element and
   structure loads and stores (0xF4). Encodings follow the ARMv7-A / ARMv8 AArch32 reference.
   The element operations are in neon_ops.h, shared with the recompiled code. Floats run on the
   host's IEEE single precision (NEON always flushes denormals to zero; that isn't modelled yet). */
#include "cpu/a32.h"

#include "hos/memory.h"

#include <math.h>
#include <string.h>

#define NEON_FMAF(x, y, z) fmaf(x, y, z)
#define NEON_MINMAXF(x, y, min) ((min) ? fminf(x, y) : fmaxf(x, y))
#define NEON_SQRTF(x) sqrtf(x)
#include "cpu/neon_ops.h"

static inline uint64_t mask_of(int esz) { return neon_mask(esz); }
static inline uint64_t lane(uint64_t v, int esz, int i) { return esz == 64 ? v : (v >> (i * esz)) & mask_of(esz); }
static inline uint64_t set_lane(uint64_t v, int esz, int i, uint64_t x)
{
    if (esz == 64) return x;
    return (v & ~(mask_of(esz) << (i * esz))) | ((x & mask_of(esz)) << (i * esz));
}

/* ---- three registers of the same length ---- */

static a32_stop three_same(a32_cpu *c, uint32_t i)
{
    uint32_t a = (i >> 8) & 15, b = (i >> 4) & 1, u = (i >> 24) & 1, sz = (i >> 20) & 3;
    uint32_t q = (i >> 6) & 1, d = ((i >> 18) & 0x10) | ((i >> 12) & 15), n = ((i >> 3) & 0x10) | ((i >> 16) & 15),
             m = ((i >> 1) & 0x10) | (i & 15);
    int regs = q ? 2 : 1, esz = 8 << sz;
    uint64_t vn[2], vm[2], vd[2], res[2];
    if (q && ((d | n | m) & 1)) return A32_UNDEF;
    if (a == 12 && b == 0) {   /* SHA1C SHA1P SHA1M SHA1SU0, SHA256H SHA256H2 SHA256SU1: Q only */
        if (!q || (u && sz == 3)) return A32_UNDEF;
        neon_sha3(u << 2 | sz, &c->vfp.d[d], &c->vfp.d[n], &c->vfp.d[m]);
        return A32_OK;
    }
    for (int r = 0; r < regs; r++) { vn[r] = c->vfp.d[n + r]; vm[r] = c->vfp.d[m + r]; vd[r] = c->vfp.d[d + r]; }

    if (a == 1 && b == 1) {   /* logic */
        for (int r = 0; r < regs; r++) res[r] = neon_logic(u << 2 | sz, vn[r], vm[r], vd[r]);
        goto store;
    }
    if (a >= 13 || (a == 12 && b == 1 && !u)) {   /* float */
        uint32_t op = (sz >> 1) & 1, key = a << 4 | b << 3 | u << 2 | op;
        if (sz & 1) return A32_UNDEF;   /* half precision */
        if ((a == 13 && b == 0 && u && op == 0) || (a == 15 && b == 0 && u)) {   /* pairwise: VPADD.F32, VPMAX/VPMIN.F32 */
            if (q) return A32_UNDEF;
            res[0] = neon_fpair(a, op, vn[0], vn[0] >> 32) | (uint64_t)neon_fpair(a, op, vm[0], vm[0] >> 32) << 32;
            goto store;
        }
        if (!neon_f3_ok(key)) return A32_UNDEF;
        for (int r = 0; r < regs; r++)
            res[r] = neon_f3(key, vn[r], vm[r], vd[r]) | (uint64_t)neon_f3(key, vn[r] >> 32, vm[r] >> 32, vd[r] >> 32) << 32;
        goto store;
    }
    if (a == 10 || (a == 11 && b == 1)) {   /* VPMAX VPMIN VPADD (integer, D only) */
        int lanes = 64 / esz;
        if (q || sz == 3) return A32_UNDEF;
        res[0] = 0;
        for (int k = 0; k < lanes; k++) {
            uint64_t src = k < lanes / 2 ? vn[0] : vm[0];
            int p = (k % (lanes / 2)) * 2;
            res[0] = set_lane(res[0], esz, k, neon_ipair(a, b, u, esz, lane(src, esz, p), lane(src, esz, p + 1)));
        }
        goto store;
    }
    if (!neon_int3_ok(a << 1 | b, u, esz)) return A32_UNDEF;
    for (int r = 0; r < regs; r++) {
        int lanes = 64 / esz;
        res[r] = 0;
        for (int k = 0; k < lanes; k++)
            res[r] = set_lane(res[r], esz, k, neon_int3(c, a << 1 | b, u, esz, lane(vn[r], esz, k), lane(vm[r], esz, k), lane(vd[r], esz, k)));
    }
store:
    for (int r = 0; r < regs; r++) c->vfp.d[d + r] = res[r];
    return A32_OK;
}

/* ---- one register and a modified immediate ---- */

static uint64_t expand_imm(uint32_t op, uint32_t cmode, uint64_t imm8)
{
    switch (cmode >> 1) {
    case 0: return imm8 << 32 | imm8;
    case 1: return (imm8 << 8) << 32 | imm8 << 8;
    case 2: return (imm8 << 16) << 32 | imm8 << 16;
    case 3: return (imm8 << 24) << 32 | imm8 << 24;
    case 4: return 0x0001000100010001ull * imm8;
    case 5: return 0x0001000100010001ull * (imm8 << 8);
    case 6: {
        uint64_t v = (cmode & 1) ? (imm8 << 16 | 0xFFFF) : (imm8 << 8 | 0xFF);
        return v << 32 | v;
    }
    default:
        if (!(cmode & 1)) {
            if (!op) return 0x0101010101010101ull * imm8;
            {
                uint64_t v = 0;
                for (int k = 0; k < 8; k++) if (imm8 >> k & 1) v |= 0xFFull << (8 * k);
                return v;
            }
        } else {
            uint64_t a = imm8 >> 7, b = (imm8 >> 6) & 1, cd = imm8 & 0x3F;
            uint64_t f = a << 31 | (b ^ 1) << 30 | (b ? 0x1Full : 0) << 25 | cd << 19;
            return f << 32 | f;
        }
    }
}

static a32_stop one_reg_imm(a32_cpu *c, uint32_t i)
{
    uint32_t op = (i >> 5) & 1, cmode = (i >> 8) & 15, q = (i >> 6) & 1, d = ((i >> 18) & 0x10) | ((i >> 12) & 15);
    uint64_t imm8 = ((i >> 17) & 0x80) | ((i >> 12) & 0x70) | (i & 15), v = expand_imm(op, cmode, imm8);
    int regs = q ? 2 : 1;
    if (q && (d & 1)) return A32_UNDEF;
    for (int r = 0; r < regs; r++) {
        uint64_t *dst = &c->vfp.d[d + r];
        bool orr_bic = (cmode & 1) && cmode < 12;
        if (orr_bic) *dst = op ? (*dst & ~v) : (*dst | v);
        else if (cmode == 15 && op) return A32_UNDEF;
        else if (cmode == 14 && op) *dst = v;          /* VMOV.I64 */
        else *dst = op ? ~v : v;                       /* VMOV / VMVN */
    }
    return A32_OK;
}

/* ---- two registers and a shift amount ---- */

static a32_stop two_reg_shift(a32_cpu *c, uint32_t i)
{
    uint32_t a = (i >> 8) & 15, u = (i >> 24) & 1, l = (i >> 7) & 1, q = (i >> 6) & 1, imm6 = (i >> 16) & 0x3F;
    uint32_t d = ((i >> 18) & 0x10) | ((i >> 12) & 15), m = ((i >> 1) & 0x10) | (i & 15);
    int esz = l ? 64 : (imm6 & 0x20) ? 32 : (imm6 & 0x10) ? 16 : 8;
    int left = l ? (int)imm6 : (int)imm6 - esz, right = l ? 64 - (int)imm6 : esz * 2 - (int)imm6;
    int regs = q ? 2 : 1, lanes = 64 / esz;
    uint64_t vm[2], vd[2], res[2];

    if (a >= 8 && a <= 10) {   /* narrowing (VSHRN...) and widening (VSHLL / VMOVL): no Q form */
        if (a == 10) {   /* VSHLL / VMOVL: D -> Q */
            uint64_t src = c->vfp.d[m], out[2] = {0, 0};
            if (d & 1 || l) return A32_UNDEF;
            for (int k = 0; k < lanes; k++) {
                uint64_t x = lane(src, esz, k);
                uint64_t w = u ? x : (uint64_t)neon_sx(x, esz);
                w = (w << left) & mask_of(esz * 2);
                out[k / (lanes / 2)] = set_lane(out[k / (lanes / 2)], esz * 2, k % (lanes / 2), w);
            }
            c->vfp.d[d] = out[0];
            c->vfp.d[d + 1] = out[1];
            return A32_OK;
        }
        {   /* Q -> D narrowing right shifts (imm6 = esz + (esz - shift)); Q selects rounding */
            uint64_t src[2] = {c->vfp.d[m], c->vfp.d[m + 1]}, out = 0;
            int sh = 2 * esz - (int)imm6;
            if (m & 1 || l) return A32_UNDEF;
            for (int k = 0; k < lanes; k++)
                out = set_lane(out, esz, k, neon_shrn(c, a, u, q, esz, sh, lane(src[k / (lanes / 2)], esz * 2, k % (lanes / 2))));
            c->vfp.d[d] = out;
            return A32_OK;
        }
    }
    if (q && ((d | m) & 1)) return A32_UNDEF;
    for (int r = 0; r < regs; r++) { vm[r] = c->vfp.d[m + r]; vd[r] = c->vfp.d[d + r]; }
    if (a >= 14) {   /* VCVT between float and fixed point (esz 32 only) */
        if (!(imm6 & 0x20)) return A32_UNDEF;
        for (int r = 0; r < regs; r++)
            res[r] = neon_cvt_fixed(u, a & 1, 64 - (int)imm6, (uint32_t)vm[r]) |
                     (uint64_t)neon_cvt_fixed(u, a & 1, 64 - (int)imm6, (uint32_t)(vm[r] >> 32)) << 32;
        goto store;
    }
    if (!neon_shimm_ok(a, u)) return A32_UNDEF;
    for (int r = 0; r < regs; r++) {
        res[r] = 0;
        for (int k = 0; k < lanes; k++)
            res[r] = set_lane(res[r], esz, k, neon_shimm(c, a, u, esz, left, right, lane(vm[r], esz, k), lane(vd[r], esz, k)));
    }
store:
    for (int r = 0; r < regs; r++) c->vfp.d[d + r] = res[r];
    return A32_OK;
}

/* ---- three registers of different lengths, and two registers and a scalar ---- */

static uint64_t get_scalar(const a32_cpu *c, uint32_t i, int esz)
{
    uint32_t vm = i & 15, mbit = (i >> 5) & 1;
    if (esz == 16) return lane(c->vfp.d[vm & 7], 16, (int)((mbit << 1) | (vm >> 3)));
    return lane(c->vfp.d[vm], 32, (int)mbit);
}

static a32_stop long_or_scalar(a32_cpu *c, uint32_t i)
{
    uint32_t a = (i >> 8) & 15, u = (i >> 24) & 1, sz = (i >> 20) & 3, scalar = (i >> 6) & 1;
    uint32_t d = ((i >> 18) & 0x10) | ((i >> 12) & 15), n = ((i >> 3) & 0x10) | ((i >> 16) & 15), m = ((i >> 1) & 0x10) | (i & 15);
    int esz = 8 << sz, lanes = 64 / esz, wide = esz * 2;

    if (scalar) {
        uint64_t s = get_scalar(c, i, esz);
        bool long_op = a == 2 || a == 3 || a == 6 || a == 7 || a == 10 || a == 11;
        if (sz == 0 || sz == 3) return A32_UNDEF;
        if (long_op) {   /* VMLAL VMLSL VMULL VQDMLAL VQDMLSL VQDMULL (scalar) */
            uint64_t src = c->vfp.d[n], out[2] = {c->vfp.d[d], c->vfp.d[d + 1]};
            if (d & 1) return A32_UNDEF;
            for (int k = 0; k < lanes; k++) {
                uint64_t acc = lane(out[k / (lanes / 2)], wide, k % (lanes / 2));
                out[k / (lanes / 2)] = set_lane(out[k / (lanes / 2)], wide, k % (lanes / 2), neon_scal_long(c, a, u, esz, lane(src, esz, k), s, acc));
            }
            c->vfp.d[d] = out[0];
            c->vfp.d[d + 1] = out[1];
            return A32_OK;
        }
        {
            int regs = u ? 2 : 1;   /* Q is bit 24 here */
            if (u && ((d | n) & 1)) return A32_UNDEF;
            if (!neon_scal_ok(a, esz)) return A32_UNDEF;
            for (int r = 0; r < regs; r++) {
                uint64_t x = c->vfp.d[n + r], z = c->vfp.d[d + r], o = 0;
                for (int k = 0; k < lanes; k++)
                    o = set_lane(o, esz, k, neon_scal(c, a, esz, lane(x, esz, k), s, lane(z, esz, k)));
                c->vfp.d[d + r] = o;
            }
            return A32_OK;
        }
    }

    /* three registers of different lengths */
    {
        uint64_t qn[2] = {c->vfp.d[n], c->vfp.d[(n + 1) & 31]}, dn = c->vfp.d[n], dm = c->vfp.d[m];
        uint64_t qd[2] = {c->vfp.d[d], c->vfp.d[(d + 1) & 31]}, qm[2] = {c->vfp.d[m], c->vfp.d[(m + 1) & 31]};
        if (a == 4 || a == 6) {   /* VADDHN / VSUBHN (and rounding forms): Q,Q -> D */
            uint64_t out = 0;
            if ((n | m) & 1) return A32_UNDEF;
            for (int k = 0; k < lanes; k++) {
                uint64_t x = lane(qn[k / (lanes / 2)], wide, k % (lanes / 2)), y = lane(qm[k / (lanes / 2)], wide, k % (lanes / 2));
                out = set_lane(out, esz, k, neon_hn(a, u, esz, x, y));
            }
            c->vfp.d[d] = out;
            return A32_OK;
        }
        if (d & 1) return A32_UNDEF;
        if (!neon_long3_ok(a, esz)) return A32_UNDEF;
        if ((a == 1 || a == 3) && (n & 1)) return A32_UNDEF;   /* VADDW / VSUBW: Vn is a Q register */
        {
            uint64_t out[2] = {qd[0], qd[1]};
            for (int k = 0; k < lanes; k++) {
                int hi = k / (lanes / 2), idx = k % (lanes / 2);
                uint64_t x = (a == 1 || a == 3) ? lane(qn[hi], wide, idx) : lane(dn, esz, k);
                out[hi] = set_lane(out[hi], wide, idx, neon_long3(c, a, u, esz, x, lane(dm, esz, k), lane(qd[hi], wide, idx)));
            }
            c->vfp.d[d] = out[0];
            c->vfp.d[d + 1] = out[1];
            return A32_OK;
        }
    }
}

/* ---- two registers, miscellaneous ---- */

static a32_stop two_reg_misc(a32_cpu *c, uint32_t i)
{
    uint32_t a = (i >> 16) & 3, b = (i >> 6) & 0x1F, sz = (i >> 18) & 3, q = (i >> 6) & 1;
    uint32_t d = ((i >> 18) & 0x10) | ((i >> 12) & 15), m = ((i >> 1) & 0x10) | (i & 15);
    int esz = 8 << sz, lanes = 64 / esz, regs = q ? 2 : 1;
    uint64_t vm[2], vd[2], res[2];
    if ((a == 0 && (b >> 2) == 3) || (a == 1 && b == 11) || (a == 2 && (b == 14 || b == 15))) {
        /* AESE AESD AESMC AESIMC (size 0), SHA1H SHA1SU1 SHA256SU0 (size 2): Q registers */
        if (sz != (a ? 2u : 0u) || ((d | m) & 1)) return A32_UNDEF;
        if (a == 0) neon_aes(b & 3, &c->vfp.d[d], &c->vfp.d[m]);
        else neon_sha2(a == 1 ? 0 : b - 13, &c->vfp.d[d], &c->vfp.d[m]);
        return A32_OK;
    }
    if (q && ((d | m) & 1) && !(a == 2 && b >= 8)) return A32_UNDEF;
    for (int r = 0; r < 2; r++) { vm[r] = c->vfp.d[(m + r) & 31]; vd[r] = c->vfp.d[(d + r) & 31]; }

    if (a == 2) {
        uint32_t op = b >> 1;
        if (op == 0) {   /* VSWP */
            for (int r = 0; r < regs; r++) { c->vfp.d[d + r] = vm[r]; c->vfp.d[m + r] = vd[r]; }
            return A32_OK;
        }
        if (op >= 1 && op <= 3) {   /* VTRN VUZP VZIP */
            int total = lanes * regs;
            uint64_t x[2] = {vd[0], vd[1]}, y[2] = {vm[0], vm[1]}, ox[2] = {0, 0}, oy[2] = {0, 0};
            uint64_t ex[16], ey[16], rx[16], ry[16];
            if (sz == 3) return A32_UNDEF;
            for (int k = 0; k < total; k++) { ex[k] = lane(x[k / lanes], esz, k % lanes); ey[k] = lane(y[k / lanes], esz, k % lanes); }
            if (op == 1) {
                for (int k = 0; k < total; k += 2) { rx[k] = ex[k]; rx[k + 1] = ey[k]; ry[k] = ex[k + 1]; ry[k + 1] = ey[k + 1]; }
            } else if (op == 2) {
                for (int k = 0; k < total / 2; k++) { rx[k] = ex[2 * k]; rx[k + total / 2] = ey[2 * k]; ry[k] = ex[2 * k + 1]; ry[k + total / 2] = ey[2 * k + 1]; }
            } else {
                for (int k = 0; k < total / 2; k++) { rx[2 * k] = ex[k]; rx[2 * k + 1] = ey[k]; ry[2 * k] = ex[k + total / 2]; ry[2 * k + 1] = ey[k + total / 2]; }
            }
            for (int k = 0; k < total; k++) { ox[k / lanes] = set_lane(ox[k / lanes], esz, k % lanes, rx[k]); oy[k / lanes] = set_lane(oy[k / lanes], esz, k % lanes, ry[k]); }
            for (int r = 0; r < regs; r++) { c->vfp.d[d + r] = ox[r]; c->vfp.d[m + r] = oy[r]; }
            return A32_OK;
        }
        if (op == 4 || op == 5) {   /* VMOVN VQMOVUN VQMOVN: Q -> D */
            uint64_t out = 0;
            int wide = esz * 2, nl = 64 / esz;
            if (m & 1 || sz == 3) return A32_UNDEF;
            for (int k = 0; k < nl; k++)
                out = set_lane(out, esz, k, neon_movn(c, b, esz, lane(vm[k / (nl / 2)], wide, k % (nl / 2))));
            c->vfp.d[d] = out;
            return A32_OK;
        }
        if (b == 12) {   /* VSHLL (shift = esize) */
            uint64_t out[2] = {0, 0};
            if (d & 1 || sz == 3) return A32_UNDEF;
            for (int k = 0; k < lanes; k++)
                out[k / (lanes / 2)] = set_lane(out[k / (lanes / 2)], esz * 2, k % (lanes / 2), lane(vm[0], esz, k) << esz);
            c->vfp.d[d] = out[0];
            c->vfp.d[d + 1] = out[1];
            return A32_OK;
        }
        return A32_UNDEF;
    }

    for (int r = 0; r < regs; r++) {
        res[r] = 0;
        if (a == 0 && b >> 1 <= 2) {   /* VREV64 VREV32 VREV16 */
            int group = (b >> 1) == 0 ? 64 : (b >> 1) == 1 ? 32 : 16, per = group / esz;
            if (esz >= group) return A32_UNDEF;
            for (int k = 0; k < lanes; k++) {
                int base = k / per * per, idx = base + (per - 1 - (k - base));
                res[r] = set_lane(res[r], esz, idx, lane(vm[r], esz, k));
            }
            continue;
        }
        if (a == 0 && ((b >> 2) == 2 || (b >> 2) == 6)) {   /* VPADDL / VPADAL */
            bool uns = (b >> 1) & 1, acc = (b >> 2) == 6;
            int wide = esz * 2;
            if (sz == 3) return A32_UNDEF;
            for (int k = 0; k < lanes / 2; k++) {
                uint64_t s = neon_paddl(uns, esz, lane(vm[r], esz, 2 * k), lane(vm[r], esz, 2 * k + 1));
                if (acc) s += lane(vd[r], wide, k);
                res[r] = set_lane(res[r], wide, k, s);
            }
            continue;
        }
        if (!neon_misc_ok(a << 5 | b >> 1, esz)) return A32_UNDEF;   /* (the Q bit dropped) */
        for (int k = 0; k < lanes; k++)
            res[r] = set_lane(res[r], esz, k, neon_misc(c, a << 5 | b >> 1, esz, lane(vm[r], esz, k)));
    }
    for (int r = 0; r < regs; r++) c->vfp.d[d + r] = res[r];
    return A32_OK;
}

/* ---- loads and stores ---- */

static bool ld_bytes(a32_cpu *c, uint32_t a, void *p, uint32_t n)
{
    if (!mem_ok(a, n, MEM_R)) { c->fault_addr = a; return false; }
    memcpy(p, g_mem + a, n);
    return true;
}

static bool st_bytes(a32_cpu *c, uint32_t a, const void *p, uint32_t n)
{
    if (!mem_ok(a, n, MEM_W)) { c->fault_addr = a; return false; }
    memcpy(g_mem + a, p, n);
    return true;
}

static a32_stop load_store(a32_cpu *c, uint32_t i)
{
    bool all = (i >> 23) & 1, l = (i >> 21) & 1;
    uint32_t rn = (i >> 16) & 15, rm = i & 15, type = (i >> 8) & 15, d = ((i >> 18) & 0x10) | ((i >> 12) & 15);
    uint32_t addr = c->r[rn], bytes = 0;
    if (!all) {   /* multiple structures */
        /* by type: VLD4 (0, 1), VLD1 x4 (2), VLD2 x2 (3), VLD3 (4, 5), VLD1 x3 (6), VLD1 (7), VLD2 (8, 9), VLD1 x2 (10) */
        static const int inter_t[11] = {4, 4, 1, 2, 3, 3, 1, 1, 2, 2, 1};   /* elements per structure */
        static const int vld1_regs[11] = {0, 0, 4, 0, 0, 0, 3, 1, 0, 0, 2};
        int esz = 8 << ((i >> 6) & 3), lanes = 64 / esz, ebytes = esz / 8;
        if (type > 10) return A32_UNDEF;
        if (inter_t[type] == 1 ? d + (uint32_t)vld1_regs[type] > 32
                               : esz == 64 || d + (uint32_t)((type == 3 ? 1 : 0) + (inter_t[type] - 1) *
                                                             ((type == 1 || type == 3 || type == 5 || type == 9) ? 2 : 1)) > 31)
            return A32_UNDEF;   /* past d31 (unpredictable): undefined before any transfer */
        if (inter_t[type] == 1) {   /* VLD1 / VST1: whole consecutive registers */
            for (int r = 0; r < vld1_regs[type]; r++) {
                uint32_t reg = d + (uint32_t)r;
                if (reg > 31) return A32_UNDEF;
                if (l ? !ld_bytes(c, addr + bytes, &c->vfp.d[reg], 8) : !st_bytes(c, addr + bytes, &c->vfp.d[reg], 8))
                    return A32_FAULT;
                bytes += 8;
            }
        } else {
            /* interleaved: element e of each structure goes to register d + r + e * inc */
            int inter = inter_t[type], groups = type == 3 ? 2 : 1;
            int inc = (type == 1 || type == 3 || type == 5 || type == 9) ? 2 : 1;
            if (esz == 64) return A32_UNDEF;
            for (int g = 0; g < groups; g++) {
                for (int k = 0; k < lanes; k++) {
                    for (int e = 0; e < inter; e++) {
                        uint32_t reg = d + (uint32_t)(g + e * inc);
                        uint64_t v = 0;
                        if (reg > 31) return A32_UNDEF;
                        if (l) {
                            if (!ld_bytes(c, addr + bytes, &v, (uint32_t)ebytes)) return A32_FAULT;
                            c->vfp.d[reg] = set_lane(c->vfp.d[reg], esz, k, v);
                        } else {
                            v = lane(c->vfp.d[reg], esz, k);
                            if (!st_bytes(c, addr + bytes, &v, (uint32_t)ebytes)) return A32_FAULT;
                        }
                        bytes += (uint32_t)ebytes;
                    }
                }
            }
        }
    } else if ((type & 0xC) == 0xC) {   /* all lanes: VLDn {Dd[]}, ... */
        int n = (int)(type & 3) + 1, sz = (int)((i >> 6) & 3), esz = 8 << sz, tbit = (i >> 5) & 1;
        int nregs_each = (n == 1) ? (tbit ? 2 : 1) : 1, inc = (n == 1) ? 1 : (tbit ? 2 : 1);
        if (!l || sz == 3 || d + (uint32_t)((n - 1) * inc + nregs_each - 1) > 31) return A32_UNDEF;
        for (int e = 0; e < n; e++) {
            uint64_t v = 0, pat = 0;
            if (!ld_bytes(c, addr + bytes, &v, (uint32_t)(esz / 8))) return A32_FAULT;
            bytes += (uint32_t)(esz / 8);
            for (int k = 0; k < 64 / esz; k++) pat = set_lane(pat, esz, k, v);
            for (int r = 0; r < nregs_each; r++) {
                uint32_t reg = d + (uint32_t)(e * inc + r);
                if (reg > 31) return A32_UNDEF;
                c->vfp.d[reg] = pat;
            }
        }
    } else {   /* single lane: VLDn / VSTn {Dd[x]}, ... */
        int n = (int)(type & 3) + 1, sz = (int)(type >> 2), esz = 8 << sz;
        uint32_t ia = (i >> 4) & 15;
        int idx = (int)(ia >> (sz + 1)), inc = 1;
        if (sz == 1 && (ia & 2)) inc = 2;
        if (sz == 2 && (ia & 4)) inc = 2;
        if (d + (uint32_t)((n - 1) * inc) > 31) return A32_UNDEF;
        for (int e = 0; e < n; e++) {
            uint32_t reg = d + (uint32_t)(e * inc);
            uint64_t v = 0;
            if (reg > 31) return A32_UNDEF;
            if (l) {
                if (!ld_bytes(c, addr + bytes, &v, (uint32_t)(esz / 8))) return A32_FAULT;
                c->vfp.d[reg] = set_lane(c->vfp.d[reg], esz, idx, v);
            } else {
                v = lane(c->vfp.d[reg], esz, idx);
                if (!st_bytes(c, addr + bytes, &v, (uint32_t)(esz / 8))) return A32_FAULT;
            }
            bytes += (uint32_t)(esz / 8);
        }
    }
    if (rm != 15)
        c->r[rn] = rm == 13 ? addr + bytes : addr + c->r[rm];
    return A32_OK;
}

/* ---- decode ---- */

a32_stop a32_exec_neon(a32_cpu *c, uint32_t i)
{
    if ((i & 0xFF100000) == 0xF4000000)
        return load_store(c, i);
    /* VEXT */
    if ((i & 0xFFB00010) == 0xF2B00000) {
        uint32_t q = (i >> 6) & 1, imm4 = (i >> 8) & 15, d = ((i >> 18) & 0x10) | ((i >> 12) & 15),
                 n = ((i >> 3) & 0x10) | ((i >> 16) & 15), m = ((i >> 1) & 0x10) | (i & 15);
        uint8_t src[32], out[16];
        uint32_t len = q ? 16 : 8;
        if ((!q && imm4 > 7) || (q && ((d | n | m) & 1))) return A32_UNDEF;
        memcpy(src, &c->vfp.d[n], len);
        memcpy(src + len, &c->vfp.d[m], len);
        memcpy(out, src + imm4, len);
        memcpy(&c->vfp.d[d], out, len);
        return A32_OK;
    }
    /* VTBL / VTBX */
    if ((i & 0xFFB00C10) == 0xF3B00800) {
        uint32_t len = ((i >> 8) & 3) + 1, x = (i >> 6) & 1, d = ((i >> 18) & 0x10) | ((i >> 12) & 15),
                 n = ((i >> 3) & 0x10) | ((i >> 16) & 15), m = ((i >> 1) & 0x10) | (i & 15);
        uint8_t table[32], idx[8], out[8];
        if (n + len > 32) return A32_UNDEF;
        memcpy(table, &c->vfp.d[n], len * 8);
        memcpy(idx, &c->vfp.d[m], 8);
        memcpy(out, &c->vfp.d[d], 8);
        for (int k = 0; k < 8; k++)
            if (idx[k] < len * 8) out[k] = table[idx[k]];
            else if (!x) out[k] = 0;
        memcpy(&c->vfp.d[d], out, 8);
        return A32_OK;
    }
    /* VDUP (scalar) */
    if ((i & 0xFFB00F90) == 0xF3B00C00) {
        uint32_t imm4 = (i >> 16) & 15, q = (i >> 6) & 1, d = ((i >> 18) & 0x10) | ((i >> 12) & 15), m = ((i >> 1) & 0x10) | (i & 15);
        int esz, idx;
        uint64_t v, pat = 0;
        if (imm4 & 1) { esz = 8; idx = (int)(imm4 >> 1); }
        else if (imm4 & 2) { esz = 16; idx = (int)(imm4 >> 2); }
        else if (imm4 & 4) { esz = 32; idx = (int)(imm4 >> 3); }
        else return A32_UNDEF;
        if (q && (d & 1)) return A32_UNDEF;
        v = lane(c->vfp.d[m], esz, idx);
        for (int k = 0; k < 64 / esz; k++) pat = set_lane(pat, esz, k, v);
        c->vfp.d[d] = pat;
        if (q) c->vfp.d[d + 1] = pat;
        return A32_OK;
    }
    if ((i & 0xFFB00810) == 0xF3B00000)
        return two_reg_misc(c, i);
    if (!(i & (1u << 23)))
        return three_same(c, i);
    if ((i & 0x00B80090) == 0x00800010)
        return one_reg_imm(c, i);
    if (i & 0x10)
        return two_reg_shift(c, i);
    if (((i >> 20) & 3) != 3)
        return long_or_scalar(c, i);
    return A32_UNDEF;
}
