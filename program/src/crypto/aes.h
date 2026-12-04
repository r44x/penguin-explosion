/* AES-128 (FIPS 197) with the modes Switch content uses: ECB (key derivation), CTR (NCA sections)
 * and XTS with Nintendo's big-endian sector tweak (NCA headers). Uses AES-NI when the CPU has it. */
#ifndef PEN_CRYPTO_AES_H
#define PEN_CRYPTO_AES_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t ek[44];   /* encryption round keys */
    uint32_t dk[44];   /* decryption round keys (equivalent inverse cipher) */
    uint8_t ek8[176];  /* the same keys as bytes, for AES-NI */
    uint8_t dk8[176];
} aes128_ctx;

void aes128_init(aes128_ctx *c, const uint8_t key[16]);
void aes128_encrypt_block(const aes128_ctx *c, const uint8_t in[16], uint8_t out[16]);
void aes128_decrypt_block(const aes128_ctx *c, const uint8_t in[16], uint8_t out[16]);

/* ECB over whole blocks (n a multiple of 16). in and out may be the same buffer. */
void aes128_ecb_decrypt(const uint8_t key[16], const void *in, void *out, size_t n);

/* CTR: ctr is the counter block for the first byte of `data`, which must start on a 16-byte
 * boundary of the stream. The counter is big-endian over the whole 16 bytes. In place. */
void aes128_ctr_crypt(const aes128_ctx *c, const uint8_t ctr[16], void *data, size_t n);

/* XTS decrypt, in place: n bytes starting at `sector`, sector_size bytes per sector, the tweak
 * being the sector number as a big-endian 128-bit value (Nintendo's variant). key = data key || tweak key. */
void aes128_xts_decrypt(const uint8_t key[32], uint64_t sector, size_t sector_size, void *data, size_t n);
void aes128_xts_encrypt(const uint8_t key[32], uint64_t sector, size_t sector_size, void *data, size_t n);

/* True when the AES-NI path is in use (for logs). */
int aes_hw_available(void);

#endif
