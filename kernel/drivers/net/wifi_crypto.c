/* SHA-1, HMAC-SHA1 and PBKDF2-HMAC-SHA1 (WPA2 passphrase -> PMK). No libc, no 64-bit division. */
#include <stdint.h>
#include "wifi.h"

typedef struct { uint32_t h[5]; uint32_t len; uint8_t buf[64]; uint32_t n; } sha1_ctx;

static uint32_t rol(uint32_t v, int s) { return (v << s) | (v >> (32 - s)); }

static void sha1_block(uint32_t h[5], const uint8_t *p) {
    uint32_t w[80];
    for (int i = 0; i < 16; i++)
        w[i] = ((uint32_t)p[i * 4] << 24) | ((uint32_t)p[i * 4 + 1] << 16) | ((uint32_t)p[i * 4 + 2] << 8) | p[i * 4 + 3];
    for (int i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20)      { f = (b & c) | (~b & d);          k = 0x5A827999u; }
        else if (i < 40) { f = b ^ c ^ d;                   k = 0x6ED9EBA1u; }
        else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDCu; }
        else             { f = b ^ c ^ d;                   k = 0xCA62C1D6u; }
        uint32_t t = rol(a, 5) + f + e + k + w[i];
        e = d; d = c; c = rol(b, 30); b = a; a = t;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
}

static void sha1_init(sha1_ctx *c) {
    c->h[0] = 0x67452301u; c->h[1] = 0xEFCDAB89u; c->h[2] = 0x98BADCFEu; c->h[3] = 0x10325476u; c->h[4] = 0xC3D2E1F0u;
    c->len = 0; c->n = 0;
}
static void sha1_update(sha1_ctx *c, const uint8_t *d, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        c->buf[c->n++] = d[i];
        if (c->n == 64) { sha1_block(c->h, c->buf); c->n = 0; }
    }
    c->len += n;
}
static void sha1_final(sha1_ctx *c, uint8_t out[20]) {
    uint32_t hi = c->len >> 29, lo = c->len << 3;
    uint8_t pad = 0x80;
    c->buf[c->n++] = pad;
    if (c->n > 56) { while (c->n < 64) c->buf[c->n++] = 0; sha1_block(c->h, c->buf); c->n = 0; }
    while (c->n < 56) c->buf[c->n++] = 0;
    c->buf[56] = (uint8_t)(hi >> 24); c->buf[57] = (uint8_t)(hi >> 16); c->buf[58] = (uint8_t)(hi >> 8); c->buf[59] = (uint8_t)hi;
    c->buf[60] = (uint8_t)(lo >> 24); c->buf[61] = (uint8_t)(lo >> 16); c->buf[62] = (uint8_t)(lo >> 8); c->buf[63] = (uint8_t)lo;
    sha1_block(c->h, c->buf);
    for (int i = 0; i < 5; i++) { out[i * 4] = (uint8_t)(c->h[i] >> 24); out[i * 4 + 1] = (uint8_t)(c->h[i] >> 16); out[i * 4 + 2] = (uint8_t)(c->h[i] >> 8); out[i * 4 + 3] = (uint8_t)c->h[i]; }
}

void sha1(const uint8_t *data, uint32_t len, uint8_t out[20]) {
    sha1_ctx c; sha1_init(&c); sha1_update(&c, data, len); sha1_final(&c, out);
}

void hmac_sha1(const uint8_t *key, uint32_t klen, const uint8_t *data, uint32_t len, uint8_t out[20]) {
    uint8_t k[64], t[20], ip[64], op[64];
    for (int i = 0; i < 64; i++) k[i] = 0;
    if (klen > 64) { sha1(key, klen, t); for (int i = 0; i < 20; i++) k[i] = t[i]; }
    else for (uint32_t i = 0; i < klen; i++) k[i] = key[i];
    for (int i = 0; i < 64; i++) { ip[i] = k[i] ^ 0x36; op[i] = k[i] ^ 0x5C; }
    sha1_ctx c;
    sha1_init(&c); sha1_update(&c, ip, 64); sha1_update(&c, data, len); sha1_final(&c, t);
    sha1_init(&c); sha1_update(&c, op, 64); sha1_update(&c, t, 20); sha1_final(&c, out);
}

void pbkdf2_sha1(const uint8_t *pass, uint32_t plen, const uint8_t *salt, uint32_t slen,
                 uint32_t iters, uint8_t *out, uint32_t outlen) {
    uint8_t s[80], u[20], t[20];
    if (slen > 76) slen = 76;
    for (uint32_t i = 0; i < slen; i++) s[i] = salt[i];
    uint32_t done = 0, blk = 1;
    while (done < outlen) {
        s[slen] = (uint8_t)(blk >> 24); s[slen + 1] = (uint8_t)(blk >> 16); s[slen + 2] = (uint8_t)(blk >> 8); s[slen + 3] = (uint8_t)blk;
        hmac_sha1(pass, plen, s, slen + 4, u);
        for (int i = 0; i < 20; i++) t[i] = u[i];
        for (uint32_t it = 1; it < iters; it++) {
            hmac_sha1(pass, plen, u, 20, u);
            for (int i = 0; i < 20; i++) t[i] ^= u[i];
        }
        for (uint32_t i = 0; i < 20 && done < outlen; i++) out[done++] = t[i];
        blk++;
    }
}

int wifi_psk_from_passphrase(const char *pass, const char *ssid, uint8_t out[32]) {
    uint32_t pl = 0, sl = 0;
    while (pass[pl]) pl++;
    while (ssid[sl]) sl++;
    if (pl < 8 || pl > 63 || sl == 0 || sl > 32) return -2;
    pbkdf2_sha1((const uint8_t *)pass, pl, (const uint8_t *)ssid, sl, 4096, out, 32);
    return 0;
}
