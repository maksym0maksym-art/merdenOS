#ifndef MERDEN_NET_CRYPTO_H
#define MERDEN_NET_CRYPTO_H

#include <stdint.h>

/* ---- SHA-256 ---- */
typedef struct {
    uint32_t h[8];
    uint8_t  buf[64];
    uint32_t buflen;
    uint32_t len_lo, len_hi;            /* довжина в БАЙТАХ */
} sha256_t;

void sha256_init(sha256_t *c);
void sha256_update(sha256_t *c, const uint8_t *data, uint32_t len);
void sha256_final(sha256_t *c, uint8_t out[32]);
void sha256_clone(sha256_t *dst, const sha256_t *src);        /* для поточного хешу розмови TLS */

void hmac_sha256(const uint8_t *key, uint32_t klen, const uint8_t *msg, uint32_t mlen, uint8_t out[32]);
void hkdf_extract(const uint8_t *salt, uint32_t slen, const uint8_t *ikm, uint32_t ilen, uint8_t prk[32]);
/* HKDF-Expand-Label з TLS 1.3 (olen <= 64) */
void hkdf_expand_label(const uint8_t secret[32], const char *label, const uint8_t *ctx, uint32_t clen,
                       uint8_t *out, uint32_t olen);

/* ---- AES-128 + GCM ---- */
typedef struct { uint8_t rk[176]; } aes128_t;
void aes128_set_key(aes128_t *a, const uint8_t key[16]);
void aes128_encrypt(const aes128_t *a, const uint8_t in[16], uint8_t out[16]);

typedef struct { aes128_t aes; uint8_t h[16]; uint64_t ht_hi[16], ht_lo[16]; } gcm_t;
void gcm_init(gcm_t *g, const uint8_t key[16]);
void gcm_seal(const gcm_t *g, const uint8_t iv[12], const uint8_t *aad, uint32_t alen,
              const uint8_t *pt, uint32_t plen, uint8_t *ct, uint8_t tag[16]);
/* 0 — тег збігся і plaintext записано; -1 — підробка */
int  gcm_open(const gcm_t *g, const uint8_t iv[12], const uint8_t *aad, uint32_t alen,
              const uint8_t *ct, uint32_t clen, const uint8_t tag[16], uint8_t *pt);

/* ---- X25519 ---- */
void x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32]);
void x25519_base(uint8_t out[32], const uint8_t scalar[32]);

/* ---- випадкові числа: RDRAND + TSC + підмішані події, усе через SHA-256 ---- */
void net_random_seed(const uint8_t *data, uint32_t len);       /* додати ентропію (час пакетів, MAC…) */
void net_random(uint8_t *out, uint32_t n);

#endif