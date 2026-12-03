/* crypto: AES-256 (decrypt, CBC) and SHA-256, written from the standards: what 7z's password mode needs. */
#ifndef CRYPTO_H
#define CRYPTO_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t rk[240];           /* 15 round keys for AES-256 */
    uint8_t inv_sbox[256];
} AesDec;

void aes256_init_decrypt(AesDec *a, const uint8_t key[32]);
void aes_cbc_decrypt(const AesDec *a, uint8_t iv[16], uint8_t *data, size_t blocks);   /* in place; iv is updated */

typedef struct {
    uint32_t h[8];
    uint8_t buf[64];
    uint32_t buflen;
    uint64_t total;
} Sha256;

void sha256_init(Sha256 *s);
void sha256_update(Sha256 *s, const uint8_t *data, size_t n);
void sha256_final(Sha256 *s, uint8_t out[32]);

#ifdef __cplusplus
}
#endif
#endif
