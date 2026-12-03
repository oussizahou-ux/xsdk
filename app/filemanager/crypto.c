#include "crypto.h"

#include <string.h>

/* ------------------------------------------------------------ AES (FIPS-197), decrypt side */

static uint8_t sbox[256], inv[256];
static int tables_ready;

static uint8_t gmul(uint8_t a, uint8_t b)
{
    uint8_t p = 0;
    while (b) {
        if (b & 1) p ^= a;
        uint8_t hi = a & 0x80;
        a <<= 1;
        if (hi) a ^= 0x1B;
        b >>= 1;
    }
    return p;
}

static void make_tables(void)
{
    if (tables_ready) return;
    for (int i = 0; i < 256; i++) {
        uint8_t x = (uint8_t)i, y = 1;
        uint8_t inverse = 0;
        if (i) {                                   /* x^254 is the inverse in GF(2^8) */
            uint8_t acc = 1, base = x;
            int e = 254;
            while (e) {
                if (e & 1) acc = gmul(acc, base);
                base = gmul(base, base);
                e >>= 1;
            }
            inverse = acc;
        }
        (void)y;
        uint8_t s = inverse;
        uint8_t r = s;
        for (int k = 0; k < 4; k++) {
            r = (uint8_t)((r << 1) | (r >> 7));
            s ^= r;
        }
        sbox[i] = s ^ 0x63;
    }
    for (int i = 0; i < 256; i++) inv[sbox[i]] = (uint8_t)i;
    tables_ready = 1;
}

void aes256_init_decrypt(AesDec *a, const uint8_t key[32])
{
    make_tables();
    memcpy(a->inv_sbox, inv, 256);
    /* key expansion for 256-bit keys: 60 words */
    uint8_t *w = a->rk;
    memcpy(w, key, 32);
    uint8_t rcon = 1;
    for (int i = 8; i < 60; i++) {
        uint8_t t[4];
        memcpy(t, w + (i - 1) * 4, 4);
        if (i % 8 == 0) {
            uint8_t t0 = t[0];
            t[0] = sbox[t[1]] ^ rcon;
            t[1] = sbox[t[2]];
            t[2] = sbox[t[3]];
            t[3] = sbox[t0];
            rcon = gmul(rcon, 2);
        } else if (i % 8 == 4) {
            for (int k = 0; k < 4; k++) t[k] = sbox[t[k]];
        }
        for (int k = 0; k < 4; k++)
            w[i * 4 + k] = w[(i - 8) * 4 + k] ^ t[k];
    }
}

static void inv_shift_sub(uint8_t *s, const uint8_t *invs)
{
    uint8_t t[16];
    /* InvShiftRows: row r rotates right by r (state is column-major: s[r + 4c]) */
    for (int c = 0; c < 4; c++)
        for (int r = 0; r < 4; r++)
            t[r + 4 * ((c + r) % 4)] = s[r + 4 * c];
    for (int i = 0; i < 16; i++)
        s[i] = invs[t[i]];
}

static void add_round_key(uint8_t *s, const uint8_t *k)
{
    for (int i = 0; i < 16; i++) s[i] ^= k[i];
}

static void inv_mix_columns(uint8_t *s)
{
    for (int c = 0; c < 4; c++) {
        uint8_t *a = s + 4 * c;
        uint8_t a0 = a[0], a1 = a[1], a2 = a[2], a3 = a[3];
        a[0] = gmul(a0, 14) ^ gmul(a1, 11) ^ gmul(a2, 13) ^ gmul(a3, 9);
        a[1] = gmul(a0, 9) ^ gmul(a1, 14) ^ gmul(a2, 11) ^ gmul(a3, 13);
        a[2] = gmul(a0, 13) ^ gmul(a1, 9) ^ gmul(a2, 14) ^ gmul(a3, 11);
        a[3] = gmul(a0, 11) ^ gmul(a1, 13) ^ gmul(a2, 9) ^ gmul(a3, 14);
    }
}

static void decrypt_block(const AesDec *a, uint8_t *b)
{
    add_round_key(b, a->rk + 14 * 16);
    for (int round = 13; round >= 1; round--) {
        inv_shift_sub(b, a->inv_sbox);
        add_round_key(b, a->rk + round * 16);
        inv_mix_columns(b);
    }
    inv_shift_sub(b, a->inv_sbox);
    add_round_key(b, a->rk);
}

void aes_cbc_decrypt(const AesDec *a, uint8_t iv[16], uint8_t *data, size_t blocks)
{
    uint8_t prev[16];
    memcpy(prev, iv, 16);
    for (size_t n = 0; n < blocks; n++) {
        uint8_t cur[16];
        uint8_t *b = data + 16 * n;
        memcpy(cur, b, 16);
        decrypt_block(a, b);
        for (int i = 0; i < 16; i++) b[i] ^= prev[i];
        memcpy(prev, cur, 16);
    }
    memcpy(iv, prev, 16);
}

/* ------------------------------------------------------------ SHA-256 (FIPS 180-4) */

static const uint32_t K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
};

#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void sha_block(uint32_t h[8], const uint8_t *p)
{
    uint32_t w[64];
    for (int i = 0; i < 16; i++)
        w[i] = ((uint32_t)p[4 * i] << 24) | ((uint32_t)p[4 * i + 1] << 16) | ((uint32_t)p[4 * i + 2] << 8) | p[4 * i + 3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = hh + S1 + ch + K[i] + w[i];
        uint32_t S0 = ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22);
        uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + mj;
        hh = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

void sha256_init(Sha256 *s)
{
    static const uint32_t init[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    memcpy(s->h, init, sizeof init);
    s->buflen = 0;
    s->total = 0;
}

void sha256_update(Sha256 *s, const uint8_t *data, size_t n)
{
    s->total += n;
    while (n) {
        size_t k = 64 - s->buflen;
        if (k > n) k = n;
        memcpy(s->buf + s->buflen, data, k);
        s->buflen += (uint32_t)k;
        data += k;
        n -= k;
        if (s->buflen == 64) {
            sha_block(s->h, s->buf);
            s->buflen = 0;
        }
    }
}

void sha256_final(Sha256 *s, uint8_t out[32])
{
    uint64_t bits = s->total * 8;
    uint8_t pad = 0x80;
    sha256_update(s, &pad, 1);
    uint8_t zero = 0;
    while (s->buflen != 56)
        sha256_update(s, &zero, 1);
    uint8_t len[8];
    for (int i = 0; i < 8; i++) len[i] = (uint8_t)(bits >> (56 - 8 * i));
    sha256_update(s, len, 8);
    for (int i = 0; i < 8; i++) {
        out[4 * i] = (uint8_t)(s->h[i] >> 24);
        out[4 * i + 1] = (uint8_t)(s->h[i] >> 16);
        out[4 * i + 2] = (uint8_t)(s->h[i] >> 8);
        out[4 * i + 3] = (uint8_t)s->h[i];
    }
}
