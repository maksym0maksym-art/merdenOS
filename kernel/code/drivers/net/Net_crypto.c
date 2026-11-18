
#include <stdint.h>
#include "../../../headers/net_crypto.h"

/* ---------- утиліти (без memcpy/memset з libc) ---------- */

static void cr_copy(uint8_t *d, const uint8_t *s, uint32_t n) { for (uint32_t i = 0; i < n; i++) d[i] = s[i]; }
static void cr_zero(uint8_t *d, uint32_t n) { for (uint32_t i = 0; i < n; i++) d[i] = 0; }
static void cr_xor(uint8_t *d, const uint8_t *s, uint32_t n) { for (uint32_t i = 0; i < n; i++) d[i] ^= s[i]; }
static uint32_t be32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static void put_be32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

/* порівняння за сталий час: 0 — рівні */
static int cr_ct_cmp(const uint8_t *a, const uint8_t *b, uint32_t n) {
    uint8_t d = 0;
    for (uint32_t i = 0; i < n; i++) d |= (uint8_t)(a[i] ^ b[i]);
    return d != 0;
}

static const uint32_t SHA_K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};
static const uint32_t SHA_H0[8] = {
    0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
};
static const uint8_t AES_SBOX[256] = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
    0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
    0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
    0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
    0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
    0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
    0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
    0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
    0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
    0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
    0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16,
};


/* ================= SHA-256 ================= */

#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void sha256_block(sha256_t *c, const uint8_t *p) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++) w[i] = be32(p + 4 * i);
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = c->h[0], b = c->h[1], cc = c->h[2], d = c->h[3], e = c->h[4], f = c->h[5], g = c->h[6], h = c->h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = h + S1 + ch + SHA_K[i] + w[i];
        uint32_t S0 = ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22);
        uint32_t mj = (a & b) ^ (a & cc) ^ (b & cc);
        uint32_t t2 = S0 + mj;
        h = g; g = f; f = e; e = d + t1; d = cc; cc = b; b = a; a = t1 + t2;
    }
    c->h[0] += a; c->h[1] += b; c->h[2] += cc; c->h[3] += d; c->h[4] += e; c->h[5] += f; c->h[6] += g; c->h[7] += h;
}

void sha256_init(sha256_t *c) {
    for (int i = 0; i < 8; i++) c->h[i] = SHA_H0[i];
    c->buflen = 0; c->len_lo = 0; c->len_hi = 0;
}

void sha256_update(sha256_t *c, const uint8_t *data, uint32_t len) {
    uint32_t old = c->len_lo;
    c->len_lo += len;
    if (c->len_lo < old) c->len_hi++;
    while (len) {
        uint32_t take = 64 - c->buflen;
        if (take > len) take = len;
        cr_copy(c->buf + c->buflen, data, take);
        c->buflen += take; data += take; len -= take;
        if (c->buflen == 64) { sha256_block(c, c->buf); c->buflen = 0; }
    }
}

void sha256_final(sha256_t *c, uint8_t out[32]) {
    uint32_t bits_hi = (c->len_hi << 3) | (c->len_lo >> 29);
    uint32_t bits_lo = c->len_lo << 3;
    uint8_t pad = 0x80;
    sha256_update(c, &pad, 1);
    uint8_t z = 0;
    while (c->buflen != 56) sha256_update(c, &z, 1);
    uint8_t lenb[8];
    put_be32(lenb, bits_hi); put_be32(lenb + 4, bits_lo);
    sha256_update(c, lenb, 8);
    for (int i = 0; i < 8; i++) put_be32(out + 4 * i, c->h[i]);
}

void sha256_clone(sha256_t *dst, const sha256_t *src) {
    for (int i = 0; i < 8; i++) dst->h[i] = src->h[i];
    cr_copy(dst->buf, src->buf, 64);
    dst->buflen = src->buflen; dst->len_lo = src->len_lo; dst->len_hi = src->len_hi;
}

/* ================= HMAC / HKDF ================= */

void hmac_sha256(const uint8_t *key, uint32_t klen, const uint8_t *msg, uint32_t mlen, uint8_t out[32]) {
    uint8_t k[64], pad[64], inner[32];
    cr_zero(k, 64);
    if (klen > 64) { sha256_t c; sha256_init(&c); sha256_update(&c, key, klen); sha256_final(&c, k); }
    else cr_copy(k, key, klen);
    sha256_t c;
    for (int i = 0; i < 64; i++) pad[i] = (uint8_t)(k[i] ^ 0x36);
    sha256_init(&c); sha256_update(&c, pad, 64); sha256_update(&c, msg, mlen); sha256_final(&c, inner);
    for (int i = 0; i < 64; i++) pad[i] = (uint8_t)(k[i] ^ 0x5c);
    sha256_init(&c); sha256_update(&c, pad, 64); sha256_update(&c, inner, 32); sha256_final(&c, out);
}

void hkdf_extract(const uint8_t *salt, uint32_t slen, const uint8_t *ikm, uint32_t ilen, uint8_t prk[32]) {
    static const uint8_t zeros[32] = {0};
    if (!salt || slen == 0) { salt = zeros; slen = 32; }
    hmac_sha256(salt, slen, ikm, ilen, prk);
}

static void hkdf_expand(const uint8_t prk[32], const uint8_t *info, uint32_t ilen, uint8_t *out, uint32_t olen) {
    uint8_t t[32], buf[32 + 128 + 1];
    uint32_t tlen = 0, done = 0;
    uint8_t ctr = 1;
    while (done < olen) {
        uint32_t n = 0;
        cr_copy(buf, t, tlen); n += tlen;
        cr_copy(buf + n, info, ilen); n += ilen;
        buf[n++] = ctr++;
        hmac_sha256(prk, 32, buf, n, t);
        tlen = 32;
        uint32_t take = olen - done < 32 ? olen - done : 32;
        cr_copy(out + done, t, take);
        done += take;
    }
}

void hkdf_expand_label(const uint8_t secret[32], const char *label, const uint8_t *ctx, uint32_t clen,
                       uint8_t *out, uint32_t olen) {
    uint8_t info[2 + 1 + 6 + 32 + 1 + 64];
    uint32_t n = 0, ll = 0;
    while (label[ll]) ll++;
    info[n++] = (uint8_t)(olen >> 8); info[n++] = (uint8_t)olen;
    info[n++] = (uint8_t)(6 + ll);
    const char *pre = "tls13 ";
    for (int i = 0; i < 6; i++) info[n++] = (uint8_t)pre[i];
    for (uint32_t i = 0; i < ll; i++) info[n++] = (uint8_t)label[i];
    info[n++] = (uint8_t)clen;
    cr_copy(info + n, ctx, clen); n += clen;
    hkdf_expand(secret, info, n, out, olen);
}

/* ================= AES-128 ================= */

void aes128_set_key(aes128_t *a, const uint8_t key[16]) {
    static const uint8_t rcon[10] = { 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1b, 0x36 };
    cr_copy(a->rk, key, 16);
    for (int i = 4; i < 44; i++) {
        uint8_t t[4];
        cr_copy(t, a->rk + 4 * (i - 1), 4);
        if (i % 4 == 0) {
            uint8_t u = t[0];
            t[0] = (uint8_t)(AES_SBOX[t[1]] ^ rcon[i / 4 - 1]);
            t[1] = AES_SBOX[t[2]]; t[2] = AES_SBOX[t[3]]; t[3] = AES_SBOX[u];
        }
        for (int j = 0; j < 4; j++) a->rk[4 * i + j] = (uint8_t)(a->rk[4 * (i - 4) + j] ^ t[j]);
    }
}

static uint8_t xt(uint8_t x) { return (uint8_t)((x << 1) ^ ((x >> 7) * 0x1b)); }

void aes128_encrypt(const aes128_t *a, const uint8_t in[16], uint8_t out[16]) {
    uint8_t s[16];
    for (int i = 0; i < 16; i++) s[i] = (uint8_t)(in[i] ^ a->rk[i]);
    for (int round = 1; round <= 10; round++) {
        uint8_t t[16];
        for (int i = 0; i < 16; i++) t[i] = AES_SBOX[s[i]];                 /* SubBytes */
        /* ShiftRows: стовпчики s[4*c + r] */
        s[0] = t[0];  s[4] = t[4];  s[8] = t[8];   s[12] = t[12];
        s[1] = t[5];  s[5] = t[9];  s[9] = t[13];  s[13] = t[1];
        s[2] = t[10]; s[6] = t[14]; s[10] = t[2];  s[14] = t[6];
        s[3] = t[15]; s[7] = t[3];  s[11] = t[7];  s[15] = t[11];
        if (round != 10) {                                                  /* MixColumns */
            for (int c = 0; c < 4; c++) {
                uint8_t *p = s + 4 * c;
                uint8_t a0 = p[0], a1 = p[1], a2 = p[2], a3 = p[3];
                uint8_t all = (uint8_t)(a0 ^ a1 ^ a2 ^ a3);
                p[0] = (uint8_t)(a0 ^ all ^ xt((uint8_t)(a0 ^ a1)));
                p[1] = (uint8_t)(a1 ^ all ^ xt((uint8_t)(a1 ^ a2)));
                p[2] = (uint8_t)(a2 ^ all ^ xt((uint8_t)(a2 ^ a3)));
                p[3] = (uint8_t)(a3 ^ all ^ xt((uint8_t)(a3 ^ a0)));
            }
        }
        for (int i = 0; i < 16; i++) s[i] ^= a->rk[16 * round + i];
    }
    cr_copy(out, s, 16);
}

/* ================= GCM ================= */

/* GHASH: 4-бітна таблична реалізація (метод Шупа): 16 записів i·H, 32 пошуки на блок */
static const uint16_t REM_4BIT[16] = { 0x0000, 0x1c20, 0x3840, 0x2460, 0x7080, 0x6ca0, 0x48c0, 0x54e0, 0xe100, 0xfd20, 0xd940, 0xc560, 0x9180, 0x8da0, 0xa9c0, 0xb5e0 };
static void ghash_reduce1(uint64_t *hi, uint64_t *lo) {            /* V·x: зсув вправо на 1 із редукцією */
    uint64_t t = (uint64_t)0 - (*lo & 1);
    *lo = (*hi << 63) | (*lo >> 1);
    *hi = (*hi >> 1) ^ (t & 0xE100000000000000ull);
}

static void ghash_table(gcm_t *g) {
    uint64_t vh = 0, vl = 0;
    for (int i = 0; i < 8; i++) vh = (vh << 8) | g->h[i];
    for (int i = 8; i < 16; i++) vl = (vl << 8) | g->h[i];
    g->ht_hi[0] = 0; g->ht_lo[0] = 0;
    g->ht_hi[8] = vh; g->ht_lo[8] = vl;
    for (int i = 4; i > 0; i >>= 1) { ghash_reduce1(&vh, &vl); g->ht_hi[i] = vh; g->ht_lo[i] = vl; }
    for (int i = 2; i < 16; i <<= 1)
        for (int j = 1; j < i; j++) { g->ht_hi[i + j] = g->ht_hi[i] ^ g->ht_hi[j]; g->ht_lo[i + j] = g->ht_lo[i] ^ g->ht_lo[j]; }
}

/* x = x·H */
static void ghash_mul(uint8_t x[16], const gcm_t *g) {
    int cnt = 15;
    uint32_t nlo = x[15], nhi = nlo >> 4;
    nlo &= 0xf;
    uint64_t zh = g->ht_hi[nlo], zl = g->ht_lo[nlo];
    for (;;) {
        uint32_t rem = (uint32_t)(zl & 0xf);
        zl = (zh << 60) | (zl >> 4);
        zh = zh >> 4;
        zh ^= (uint64_t)REM_4BIT[rem] << 48;
        zh ^= g->ht_hi[nhi]; zl ^= g->ht_lo[nhi];
        if (--cnt < 0) break;
        nlo = x[cnt]; nhi = nlo >> 4; nlo &= 0xf;
        rem = (uint32_t)(zl & 0xf);
        zl = (zh << 60) | (zl >> 4);
        zh = zh >> 4;
        zh ^= (uint64_t)REM_4BIT[rem] << 48;
        zh ^= g->ht_hi[nlo]; zl ^= g->ht_lo[nlo];
    }
    for (int i = 0; i < 8; i++) { x[i] = (uint8_t)(zh >> (56 - 8 * i)); x[8 + i] = (uint8_t)(zl >> (56 - 8 * i)); }
}

static void ghash_update(uint8_t y[16], const gcm_t *g, const uint8_t *data, uint32_t len) {
    while (len) {
        uint8_t blk[16];
        uint32_t n = len < 16 ? len : 16;
        cr_zero(blk, 16); cr_copy(blk, data, n);
        cr_xor(y, blk, 16);
        ghash_mul(y, g);
        data += n; len -= n;
    }
}

void gcm_init(gcm_t *g, const uint8_t key[16]) {
    uint8_t zero[16];
    aes128_set_key(&g->aes, key);
    cr_zero(zero, 16);
    aes128_encrypt(&g->aes, zero, g->h);
    ghash_table(g);
}

static void gcm_ctr(const gcm_t *g, const uint8_t iv[12], const uint8_t *in, uint32_t len, uint8_t *out) {
    uint8_t cb[16], ks[16];
    cr_copy(cb, iv, 12);
    uint32_t ctr = 2;
    while (len) {
        put_be32(cb + 12, ctr++);
        aes128_encrypt(&g->aes, cb, ks);
        uint32_t n = len < 16 ? len : 16;
        for (uint32_t i = 0; i < n; i++) out[i] = (uint8_t)(in[i] ^ ks[i]);
        in += n; out += n; len -= n;
    }
}

static void gcm_tag(const gcm_t *g, const uint8_t iv[12], const uint8_t *aad, uint32_t alen,
                    const uint8_t *ct, uint32_t clen, uint8_t tag[16]) {
    uint8_t y[16], lenb[16], j0[16], ek[16];
    cr_zero(y, 16);
    ghash_update(y, g, aad, alen);
    ghash_update(y, g, ct, clen);
    cr_zero(lenb, 16);
    put_be32(lenb + 4, alen << 3); put_be32(lenb, alen >> 29);
    put_be32(lenb + 12, clen << 3); put_be32(lenb + 8, clen >> 29);
    cr_xor(y, lenb, 16);
    ghash_mul(y, g);
    cr_copy(j0, iv, 12); put_be32(j0 + 12, 1);
    aes128_encrypt(&g->aes, j0, ek);
    for (int i = 0; i < 16; i++) tag[i] = (uint8_t)(y[i] ^ ek[i]);
}

void gcm_seal(const gcm_t *g, const uint8_t iv[12], const uint8_t *aad, uint32_t alen,
              const uint8_t *pt, uint32_t plen, uint8_t *ct, uint8_t tag[16]) {
    gcm_ctr(g, iv, pt, plen, ct);
    gcm_tag(g, iv, aad, alen, ct, plen, tag);
}

int gcm_open(const gcm_t *g, const uint8_t iv[12], const uint8_t *aad, uint32_t alen,
             const uint8_t *ct, uint32_t clen, const uint8_t tag[16], uint8_t *pt) {
    uint8_t want[16];
    gcm_tag(g, iv, aad, alen, ct, clen, want);
    if (cr_ct_cmp(want, tag, 16)) return -1;
    gcm_ctr(g, iv, ct, clen, pt);
    return 0;
}

/* ================= X25519 (поле 2^255-19, 8 лімбів по 32 біти) ================= */

typedef uint32_t fe[8];

static void fe_copy(fe r, const fe a) { for (int i = 0; i < 8; i++) r[i] = a[i]; }

/* додає 38*carry до r, поки є перенос */
static void fe_fold(fe r, uint64_t carry) {
    while (carry) {
        uint64_t c = carry * 38;
        for (int i = 0; i < 8; i++) { c += r[i]; r[i] = (uint32_t)c; c >>= 32; }
        carry = c;
    }
}

static void fe_add(fe r, const fe a, const fe b) {
    uint64_t c = 0;
    for (int i = 0; i < 8; i++) { c += (uint64_t)a[i] + b[i]; r[i] = (uint32_t)c; c >>= 32; }
    fe_fold(r, c);
}

static void fe_sub(fe r, const fe a, const fe b) {
    uint32_t borrow = 0;
    for (int i = 0; i < 8; i++) {
        uint64_t t = (uint64_t)a[i] - b[i] - borrow;
        r[i] = (uint32_t)t;
        borrow = (uint32_t)((t >> 32) & 1);
    }
    while (borrow) {                     /* 2^256 ≡ 38: віднімаємо 38 замість позичення */
        uint32_t br = 0;
        uint64_t t = (uint64_t)r[0] - 38;
        r[0] = (uint32_t)t; br = (uint32_t)((t >> 32) & 1);
        for (int i = 1; i < 8 && br; i++) { t = (uint64_t)r[i] - br; r[i] = (uint32_t)t; br = (uint32_t)((t >> 32) & 1); }
        borrow = br;
    }
}

static void fe_mul(fe r, const fe a, const fe b) {
    uint32_t t[16];
    for (int i = 0; i < 16; i++) t[i] = 0;
    for (int i = 0; i < 8; i++) {
        uint64_t c = 0;
        for (int j = 0; j < 8; j++) { c += (uint64_t)a[i] * b[j] + t[i + j]; t[i + j] = (uint32_t)c; c >>= 32; }
        t[i + 8] = (uint32_t)c;
    }
    uint64_t c = 0;
    for (int i = 0; i < 8; i++) { c += (uint64_t)t[i] + (uint64_t)t[i + 8] * 38; r[i] = (uint32_t)c; c >>= 32; }
    fe_fold(r, c);
}

static void fe_mul_small(fe r, const fe a, uint32_t k) {
    uint64_t c = 0;
    for (int i = 0; i < 8; i++) { c += (uint64_t)a[i] * k; r[i] = (uint32_t)c; c >>= 32; }
    fe_fold(r, c);
}

static void fe_sq(fe r, const fe a) { fe_mul(r, a, a); }

static void fe_sqn(fe r, const fe a, int n) { fe_sq(r, a); for (int i = 1; i < n; i++) fe_sq(r, r); }

static void fe_inv(fe out, const fe z) {                  /* z^(p-2) */
    fe t0, t1, t2, t3, z2_5_0, z2_10_0, z2_20_0, z2_50_0, z2_100_0;
    fe_sq(t0, z);                       /* z^2 */
    fe_sqn(t1, t0, 2);                  /* z^8 */
    fe_mul(t1, z, t1);                  /* z^9 */
    fe_mul(t0, t0, t1);                 /* z^11 */
    fe_sq(t2, t0);                      /* z^22 */
    fe_mul(z2_5_0, t1, t2);             /* z^31 = 2^5-1 */
    fe_sqn(t2, z2_5_0, 5);  fe_mul(z2_10_0, t2, z2_5_0);
    fe_sqn(t2, z2_10_0, 10); fe_mul(z2_20_0, t2, z2_10_0);
    fe_sqn(t2, z2_20_0, 20); fe_mul(t2, t2, z2_20_0);          /* 2^40-1 */
    fe_sqn(t2, t2, 10);      fe_mul(z2_50_0, t2, z2_10_0);
    fe_sqn(t2, z2_50_0, 50); fe_mul(z2_100_0, t2, z2_50_0);
    fe_sqn(t2, z2_100_0, 100); fe_mul(t2, t2, z2_100_0);       /* 2^200-1 */
    fe_sqn(t2, t2, 50);      fe_mul(t2, t2, z2_50_0);          /* 2^250-1 */
    fe_sqn(t2, t2, 5);
    fe_mul(out, t2, t0);                /* z^(2^255-21) */
    (void)t3;
}

static const uint32_t P25519[8] = { 0xffffffedu, 0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu, 0x7fffffffu };

/* повне зведення в [0, p) і запис у 32 байти little-endian */
static void fe_to_bytes(uint8_t out[32], const fe a) {
    uint32_t r[8], t[8];
    for (int i = 0; i < 8; i++) r[i] = a[i];
    for (int pass = 0; pass < 3; pass++) {
        uint32_t borrow = 0;
        for (int i = 0; i < 8; i++) {
            uint64_t d = (uint64_t)r[i] - P25519[i] - borrow;
            t[i] = (uint32_t)d;
            borrow = (uint32_t)((d >> 32) & 1);
        }
        uint32_t mask = 0u - borrow;                           /* borrow=1: r < p, лишаємо r */
        for (int i = 0; i < 8; i++) r[i] = (r[i] & mask) | (t[i] & ~mask);
    }
    for (int i = 0; i < 8; i++) { out[4 * i] = (uint8_t)r[i]; out[4 * i + 1] = (uint8_t)(r[i] >> 8); out[4 * i + 2] = (uint8_t)(r[i] >> 16); out[4 * i + 3] = (uint8_t)(r[i] >> 24); }
}

static void fe_from_bytes(fe r, const uint8_t in[32]) {
    for (int i = 0; i < 8; i++) r[i] = (uint32_t)in[4 * i] | ((uint32_t)in[4 * i + 1] << 8) | ((uint32_t)in[4 * i + 2] << 16) | ((uint32_t)in[4 * i + 3] << 24);
}

static void fe_cswap(fe a, fe b, uint32_t swap) {
    uint32_t mask = 0u - swap;
    for (int i = 0; i < 8; i++) { uint32_t x = mask & (a[i] ^ b[i]); a[i] ^= x; b[i] ^= x; }
}

void x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32]) {
    uint8_t k[32], u[32];
    cr_copy(k, scalar, 32);
    k[0] &= 248; k[31] &= 127; k[31] |= 64;
    cr_copy(u, point, 32);
    u[31] &= 127;

    fe x1, x2, z2, x3, z3, A, AA, B, BB, E, C, D, DA, CB, tmp;
    fe_from_bytes(x1, u);
    for (int i = 0; i < 8; i++) { x2[i] = 0; z2[i] = 0; z3[i] = 0; }
    x2[0] = 1; z3[0] = 1;
    fe_copy(x3, x1);

    uint32_t swap = 0;
    for (int t = 254; t >= 0; t--) {
        uint32_t kt = (k[t >> 3] >> (t & 7)) & 1;
        swap ^= kt;
        fe_cswap(x2, x3, swap); fe_cswap(z2, z3, swap);
        swap = kt;

        fe_add(A, x2, z2);   fe_sq(AA, A);
        fe_sub(B, x2, z2);   fe_sq(BB, B);
        fe_sub(E, AA, BB);
        fe_add(C, x3, z3);   fe_sub(D, x3, z3);
        fe_mul(DA, D, A);    fe_mul(CB, C, B);
        fe_add(tmp, DA, CB); fe_sq(x3, tmp);
        fe_sub(tmp, DA, CB); fe_sq(tmp, tmp); fe_mul(z3, x1, tmp);
        fe_mul(x2, AA, BB);
        fe_mul_small(tmp, E, 121665); fe_add(tmp, AA, tmp); fe_mul(z2, E, tmp);
    }
    fe_cswap(x2, x3, swap); fe_cswap(z2, z3, swap);

    fe_inv(tmp, z2);
    fe_mul(tmp, x2, tmp);
    fe_to_bytes(out, tmp);
}

void x25519_base(uint8_t out[32], const uint8_t scalar[32]) {
    uint8_t base[32];
    cr_zero(base, 32); base[0] = 9;
    x25519(out, scalar, base);
}

/* ================= випадкові числа ================= */

static uint8_t  rnd_pool[32];
static uint32_t rnd_ctr;
static int      rnd_inited;

static uint32_t rd_tsc_lo(void) { uint32_t lo, hi; __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi)); return lo ^ (hi * 2654435761u); }

static int cpu_has_rdrand(void) {
    uint32_t a = 1, b, c = 0, d;
    __asm__ volatile ("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    return (c >> 30) & 1;
}

static int rdrand32(uint32_t *v) {
    for (int i = 0; i < 10; i++) {
        uint32_t x; uint8_t ok;
        __asm__ volatile (".byte 0x0f, 0xc7, 0xf0; setc %1" : "=a"(x), "=qm"(ok) : : "cc");
        if (ok) { *v = x; return 1; }
    }
    return 0;
}

static void pool_mix(const uint8_t *data, uint32_t len) {
    sha256_t c;
    sha256_init(&c);
    sha256_update(&c, rnd_pool, 32);
    sha256_update(&c, data, len);
    sha256_final(&c, rnd_pool);
}

void net_random_seed(const uint8_t *data, uint32_t len) { pool_mix(data, len); }

void net_random(uint8_t *out, uint32_t n) {
    uint8_t ent[48];
    int have = rnd_inited ? 0 : 1;
    if (!rnd_inited) { cr_zero(rnd_pool, 32); rnd_inited = 1; }
    (void)have;
    static int rd_ok = -1;
    if (rd_ok < 0) rd_ok = cpu_has_rdrand();
    uint32_t words = 0;
    for (int i = 0; i < 8; i++) {                            /* до 8 слів RDRAND */
        uint32_t v = 0;
        if (rd_ok && rdrand32(&v)) { put_be32(ent + 4 * words, v); words++; if (words >= 8) break; }
    }
    uint32_t pos = words * 4;
    if (pos > 32) pos = 32;
    put_be32(ent + 32, rd_tsc_lo()); put_be32(ent + 36, rd_tsc_lo()); put_be32(ent + 40, ++rnd_ctr);
    pool_mix(ent, 44);
    while (n) {
        uint8_t blk[32];
        sha256_t c;
        sha256_init(&c);
        sha256_update(&c, rnd_pool, 32);
        uint8_t tag = 0x01;
        sha256_update(&c, &tag, 1);
        put_be32(ent, ++rnd_ctr); put_be32(ent + 4, rd_tsc_lo());
        sha256_update(&c, ent, 8);
        sha256_final(&c, blk);
        uint32_t take = n < 32 ? n : 32;
        cr_copy(out, blk, take);
        out += take; n -= take;
        pool_mix(blk, 32);                                   /* вихід не відновлює внутрішній стан */
    }
}