#include "crypto/aes.h"

#include <string.h>

#if defined(_M_X64) || defined(__x86_64__)
#define PEN_AESNI 1
#include <emmintrin.h>
#include <wmmintrin.h>
#ifdef _MSC_VER
#include <intrin.h>
#define AESNI_FN
#else
#include <cpuid.h>
#define AESNI_FN __attribute__((target("aes,sse2")))
#endif
#endif

/* ---- tables, computed once instead of stored ------------------------------------------- */

static uint8_t g_sbox[256], g_isbox[256];
static uint32_t g_te[4][256], g_td[4][256];
static int g_ready, g_hw;

static uint8_t xtime(uint8_t x) { return (uint8_t)((x << 1) ^ ((x & 0x80) ? 0x1B : 0)); }

static uint8_t gmul(uint8_t a, uint8_t b)
{
    uint8_t r = 0;
    while (b) {
        if (b & 1)
            r ^= a;
        a = xtime(a);
        b >>= 1;
    }
    return r;
}

static uint32_t ror8(uint32_t x) { return (x >> 8) | (x << 24); }
static uint8_t rotl8(uint8_t x, int s) { return (uint8_t)((x << s) | (x >> (8 - s))); }

static void tables_init(void)
{
    uint8_t p = 1, q = 1;
    if (g_ready)
        return;
    /* S-box from the multiplicative inverse (p * q == 1 walks the field by powers of 3) */
    do {
        p = (uint8_t)(p ^ (p << 1) ^ ((p & 0x80) ? 0x1B : 0));
        q ^= (uint8_t)(q << 1);
        q ^= (uint8_t)(q << 2);
        q ^= (uint8_t)(q << 4);
        if (q & 0x80)
            q ^= 0x09;
        g_sbox[p] = (uint8_t)(q ^ rotl8(q, 1) ^ rotl8(q, 2) ^ rotl8(q, 3) ^ rotl8(q, 4) ^ 0x63);
    } while (p != 1);
    g_sbox[0] = 0x63;
    for (int i = 0; i < 256; i++)
        g_isbox[g_sbox[i]] = (uint8_t)i;
    for (int i = 0; i < 256; i++) {
        uint8_t s = g_sbox[i], t = g_isbox[i];
        uint32_t e = ((uint32_t)xtime(s) << 24) | ((uint32_t)s << 16) | ((uint32_t)s << 8) | (uint32_t)(xtime(s) ^ s);
        uint32_t d = ((uint32_t)gmul(t, 14) << 24) | ((uint32_t)gmul(t, 9) << 16) |
                     ((uint32_t)gmul(t, 13) << 8) | (uint32_t)gmul(t, 11);
        for (int k = 0; k < 4; k++) {
            g_te[k][i] = e;
            g_td[k][i] = d;
            e = ror8(e);
            d = ror8(d);
        }
    }
#ifdef PEN_AESNI
#ifdef _MSC_VER
    {
        int r[4];
        __cpuid(r, 1);
        g_hw = (r[2] >> 25) & 1;
    }
#else
    {
        unsigned a, b, c, d;
        g_hw = __get_cpuid(1, &a, &b, &c, &d) ? (int)((c >> 25) & 1) : 0;
    }
#endif
#endif
    g_ready = 1;
}

int aes_hw_available(void)
{
    tables_init();
    return g_hw;
}

static uint32_t get32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

void aes128_init(aes128_ctx *c, const uint8_t key[16])
{
    static const uint8_t rcon[10] = {0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1B, 0x36};
    uint32_t *w = c->ek;
    tables_init();
    for (int i = 0; i < 4; i++)
        w[i] = get32(key + 4 * i);
    for (int i = 4; i < 44; i++) {
        uint32_t t = w[i - 1];
        if (i % 4 == 0) {
            t = ((uint32_t)g_sbox[(t >> 16) & 0xff] << 24) | ((uint32_t)g_sbox[(t >> 8) & 0xff] << 16) |
                ((uint32_t)g_sbox[t & 0xff] << 8) | g_sbox[t >> 24];
            t ^= (uint32_t)rcon[i / 4 - 1] << 24;
        }
        w[i] = w[i - 4] ^ t;
    }
    /* equivalent inverse cipher: rounds reversed, InvMixColumns on the inner ones */
    for (int r = 0; r <= 10; r++) {
        for (int k = 0; k < 4; k++) {
            uint32_t v = c->ek[(10 - r) * 4 + k];
            if (r > 0 && r < 10)
                v = g_td[0][g_sbox[v >> 24]] ^ g_td[1][g_sbox[(v >> 16) & 0xff]] ^
                    g_td[2][g_sbox[(v >> 8) & 0xff]] ^ g_td[3][g_sbox[v & 0xff]];
            c->dk[r * 4 + k] = v;
        }
    }
    for (int i = 0; i < 44; i++) {
        put32(c->ek8 + 4 * i, c->ek[i]);
        put32(c->dk8 + 4 * i, c->dk[i]);
    }
}

#ifdef PEN_AESNI
AESNI_FN static void hw_encrypt(const aes128_ctx *c, const uint8_t in[16], uint8_t out[16])
{
    __m128i b = _mm_xor_si128(_mm_loadu_si128((const __m128i *)in), _mm_loadu_si128((const __m128i *)c->ek8));
    for (int r = 1; r < 10; r++)
        b = _mm_aesenc_si128(b, _mm_loadu_si128((const __m128i *)(c->ek8 + 16 * r)));
    b = _mm_aesenclast_si128(b, _mm_loadu_si128((const __m128i *)(c->ek8 + 160)));
    _mm_storeu_si128((__m128i *)out, b);
}

AESNI_FN static void hw_decrypt(const aes128_ctx *c, const uint8_t in[16], uint8_t out[16])
{
    __m128i b = _mm_xor_si128(_mm_loadu_si128((const __m128i *)in), _mm_loadu_si128((const __m128i *)c->dk8));
    for (int r = 1; r < 10; r++)
        b = _mm_aesdec_si128(b, _mm_loadu_si128((const __m128i *)(c->dk8 + 16 * r)));
    b = _mm_aesdeclast_si128(b, _mm_loadu_si128((const __m128i *)(c->dk8 + 160)));
    _mm_storeu_si128((__m128i *)out, b);
}
#endif

static void sw_encrypt(const aes128_ctx *c, const uint8_t in[16], uint8_t out[16])
{
    const uint32_t *rk = c->ek;
    uint32_t s0 = get32(in) ^ rk[0], s1 = get32(in + 4) ^ rk[1], s2 = get32(in + 8) ^ rk[2],
             s3 = get32(in + 12) ^ rk[3], t0, t1, t2, t3;
    for (int r = 1; r < 10; r++) {
        rk += 4;
        t0 = g_te[0][s0 >> 24] ^ g_te[1][(s1 >> 16) & 0xff] ^ g_te[2][(s2 >> 8) & 0xff] ^ g_te[3][s3 & 0xff] ^ rk[0];
        t1 = g_te[0][s1 >> 24] ^ g_te[1][(s2 >> 16) & 0xff] ^ g_te[2][(s3 >> 8) & 0xff] ^ g_te[3][s0 & 0xff] ^ rk[1];
        t2 = g_te[0][s2 >> 24] ^ g_te[1][(s3 >> 16) & 0xff] ^ g_te[2][(s0 >> 8) & 0xff] ^ g_te[3][s1 & 0xff] ^ rk[2];
        t3 = g_te[0][s3 >> 24] ^ g_te[1][(s0 >> 16) & 0xff] ^ g_te[2][(s1 >> 8) & 0xff] ^ g_te[3][s2 & 0xff] ^ rk[3];
        s0 = t0; s1 = t1; s2 = t2; s3 = t3;
    }
    rk += 4;
#define SB(x, sh) ((uint32_t)g_sbox[((x) >> (sh)) & 0xff] << (sh))
    put32(out, (SB(s0, 24) | SB(s1, 16) | SB(s2, 8) | SB(s3, 0)) ^ rk[0]);
    put32(out + 4, (SB(s1, 24) | SB(s2, 16) | SB(s3, 8) | SB(s0, 0)) ^ rk[1]);
    put32(out + 8, (SB(s2, 24) | SB(s3, 16) | SB(s0, 8) | SB(s1, 0)) ^ rk[2]);
    put32(out + 12, (SB(s3, 24) | SB(s0, 16) | SB(s1, 8) | SB(s2, 0)) ^ rk[3]);
#undef SB
}

static void sw_decrypt(const aes128_ctx *c, const uint8_t in[16], uint8_t out[16])
{
    const uint32_t *rk = c->dk;
    uint32_t s0 = get32(in) ^ rk[0], s1 = get32(in + 4) ^ rk[1], s2 = get32(in + 8) ^ rk[2],
             s3 = get32(in + 12) ^ rk[3], t0, t1, t2, t3;
    for (int r = 1; r < 10; r++) {
        rk += 4;
        t0 = g_td[0][s0 >> 24] ^ g_td[1][(s3 >> 16) & 0xff] ^ g_td[2][(s2 >> 8) & 0xff] ^ g_td[3][s1 & 0xff] ^ rk[0];
        t1 = g_td[0][s1 >> 24] ^ g_td[1][(s0 >> 16) & 0xff] ^ g_td[2][(s3 >> 8) & 0xff] ^ g_td[3][s2 & 0xff] ^ rk[1];
        t2 = g_td[0][s2 >> 24] ^ g_td[1][(s1 >> 16) & 0xff] ^ g_td[2][(s0 >> 8) & 0xff] ^ g_td[3][s3 & 0xff] ^ rk[2];
        t3 = g_td[0][s3 >> 24] ^ g_td[1][(s2 >> 16) & 0xff] ^ g_td[2][(s1 >> 8) & 0xff] ^ g_td[3][s0 & 0xff] ^ rk[3];
        s0 = t0; s1 = t1; s2 = t2; s3 = t3;
    }
    rk += 4;
#define IB(x, sh) ((uint32_t)g_isbox[((x) >> (sh)) & 0xff] << (sh))
    put32(out, (IB(s0, 24) | IB(s3, 16) | IB(s2, 8) | IB(s1, 0)) ^ rk[0]);
    put32(out + 4, (IB(s1, 24) | IB(s0, 16) | IB(s3, 8) | IB(s2, 0)) ^ rk[1]);
    put32(out + 8, (IB(s2, 24) | IB(s1, 16) | IB(s0, 8) | IB(s3, 0)) ^ rk[2]);
    put32(out + 12, (IB(s3, 24) | IB(s2, 16) | IB(s1, 8) | IB(s0, 0)) ^ rk[3]);
#undef IB
}

void aes128_encrypt_block(const aes128_ctx *c, const uint8_t in[16], uint8_t out[16])
{
#ifdef PEN_AESNI
    if (g_hw) {
        hw_encrypt(c, in, out);
        return;
    }
#endif
    sw_encrypt(c, in, out);
}

void aes128_decrypt_block(const aes128_ctx *c, const uint8_t in[16], uint8_t out[16])
{
#ifdef PEN_AESNI
    if (g_hw) {
        hw_decrypt(c, in, out);
        return;
    }
#endif
    sw_decrypt(c, in, out);
}

void aes128_ecb_decrypt(const uint8_t key[16], const void *in, void *out, size_t n)
{
    aes128_ctx c;
    const uint8_t *src = in;
    uint8_t *dst = out, tmp[16];
    aes128_init(&c, key);
    for (size_t i = 0; i + 16 <= n; i += 16) {
        aes128_decrypt_block(&c, src + i, tmp);
        memcpy(dst + i, tmp, 16);
    }
}

void aes128_ctr_crypt(const aes128_ctx *c, const uint8_t ctr[16], void *data, size_t n)
{
    uint8_t cb[16], ks[16], *p = data;
    memcpy(cb, ctr, 16);
    while (n) {
        size_t k = n < 16 ? n : 16;
        aes128_encrypt_block(c, cb, ks);
        for (size_t i = 0; i < k; i++)
            p[i] ^= ks[i];
        p += k;
        n -= k;
        for (int i = 15; i >= 0; i--)
            if (++cb[i])
                break;
    }
}

static void xts_mul_alpha(uint8_t t[16])
{
    uint8_t carry = 0;
    for (int j = 0; j < 16; j++) {
        uint8_t nc = (uint8_t)(t[j] >> 7);
        t[j] = (uint8_t)((t[j] << 1) | carry);
        carry = nc;
    }
    if (carry)
        t[0] ^= 0x87;
}

static void xts_crypt(const uint8_t key[32], uint64_t sector, size_t sector_size, void *data, size_t n, int enc)
{
    aes128_ctx k1, k2;
    uint8_t *p = data;
    aes128_init(&k1, key);
    aes128_init(&k2, key + 16);
    for (size_t off = 0; off + sector_size <= n; off += sector_size, sector++) {
        uint8_t tw[16] = {0}, b[16];
        for (int i = 0; i < 8; i++)
            tw[15 - i] = (uint8_t)(sector >> (8 * i));
        aes128_encrypt_block(&k2, tw, tw);
        for (size_t i = 0; i < sector_size; i += 16) {
            uint8_t *blk = p + off + i;
            for (int j = 0; j < 16; j++)
                b[j] = blk[j] ^ tw[j];
            if (enc)
                aes128_encrypt_block(&k1, b, b);
            else
                aes128_decrypt_block(&k1, b, b);
            for (int j = 0; j < 16; j++)
                blk[j] = b[j] ^ tw[j];
            xts_mul_alpha(tw);
        }
    }
}

void aes128_xts_decrypt(const uint8_t key[32], uint64_t sector, size_t sector_size, void *data, size_t n)
{
    xts_crypt(key, sector, sector_size, data, n, 0);
}

void aes128_xts_encrypt(const uint8_t key[32], uint64_t sector, size_t sector_size, void *data, size_t n)
{
    xts_crypt(key, sector, sector_size, data, n, 1);
}
