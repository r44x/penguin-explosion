/* AES, XTS, CTR and SHA-256 against published test vectors (FIPS 197, IEEE 1619, SP 800-38A, FIPS 180). */
#include "test.h"
#include "crypto/aes.h"
#include "crypto/sha256.h"
#include "crypto/keys.h"

static void unhex(const char *s, uint8_t *out)
{
    size_t n = strlen(s) / 2;
    keys_parse_hex(s, out, n);
}

static int same(const uint8_t *a, const char *hex)
{
    uint8_t b[64];
    size_t n = strlen(hex) / 2;
    unhex(hex, b);
    return memcmp(a, b, n) == 0;
}

int main(void)
{
    aes128_ctx c;
    uint8_t key[32], in[64], out[64];

    /* FIPS 197 appendix C.1 */
    unhex("000102030405060708090a0b0c0d0e0f", key);
    unhex("00112233445566778899aabbccddeeff", in);
    aes128_init(&c, key);
    aes128_encrypt_block(&c, in, out);
    CHECK(same(out, "69c4e0d86a7b0430d8cdb78070b4c55a"));
    aes128_decrypt_block(&c, out, out);
    CHECK(same(out, "00112233445566778899aabbccddeeff"));
    aes128_ecb_decrypt(key, (const uint8_t[16]){0x69, 0xc4, 0xe0, 0xd8, 0x6a, 0x7b, 0x04, 0x30, 0xd8, 0xcd, 0xb7,
                                                0x80, 0x70, 0xb4, 0xc5, 0x5a}, out, 16);
    CHECK(same(out, "00112233445566778899aabbccddeeff"));

    /* SP 800-38A F.5.1, blocks 1-2 (the counter carries out of the last byte) */
    unhex("2b7e151628aed2a6abf7158809cf4f3c", key);
    aes128_init(&c, key);
    unhex("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51", in);
    {
        uint8_t ctr[16];
        unhex("f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff", ctr);
        memcpy(out, in, 32);
        aes128_ctr_crypt(&c, ctr, out, 32);
        CHECK(same(out, "874d6191b620e3261bef6864990db6ce9806f66b7970fdff8617187bb9fffdff"));
    }

    /* IEEE 1619 XTS-AES-128 vector 1 (sector 0: the same in Nintendo's big-endian tweak) */
    memset(key, 0, 32);
    memset(out, 0, 32);
    aes128_xts_encrypt(key, 0, 32, out, 32);
    CHECK(same(out, "917cf69ebd68b2ec9b9fe9a3eadda692cd43d2f59598ed858c02c2652fbf922e"));
    aes128_xts_decrypt(key, 0, 32, out, 32);
    for (int i = 0; i < 32; i++)
        CHECK(out[i] == 0);
    /* round trip over several sectors with a big-endian sector number */
    for (int i = 0; i < 32; i++)
        key[i] = (uint8_t)(i * 7 + 1);
    {
        uint8_t buf[0x600], orig[0x600];
        for (int i = 0; i < 0x600; i++)
            orig[i] = buf[i] = (uint8_t)(i * 31);
        aes128_xts_encrypt(key, 0x123456789ull, 0x200, buf, sizeof buf);
        CHECK(memcmp(buf, orig, sizeof buf) != 0);
        aes128_xts_decrypt(key, 0x123456789ull, 0x200, buf, sizeof buf);
        CHECK(memcmp(buf, orig, sizeof buf) == 0);
    }

    /* FIPS 180-2 */
    sha256("abc", 3, out);
    CHECK(same(out, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    sha256("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56, out);
    CHECK(same(out, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
    {
        sha256_ctx s;
        uint8_t a[1000];
        memset(a, 'a', sizeof a);
        sha256_init(&s);
        for (int i = 0; i < 1000; i++)
            sha256_update(&s, a, sizeof a);
        sha256_final(&s, out);
        CHECK(same(out, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
    }
    TEST_DONE();
}
