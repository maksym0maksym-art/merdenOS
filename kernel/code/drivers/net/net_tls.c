/*
 * TLS 1.3 клієнт для MerdenOS: TLS_AES_128_GCM_SHA256 + X25519.
 *
 * ВАЖЛИВО: сертифікат сервера НЕ перевіряється. Трафік зашифрований і захищений від підміни
 * записів (AEAD), Finished перевіряється, але особу сервера ми не підтверджуємо — активний
 * зловмисник «посередині» може видати себе за сервер. Для хобі-браузера це прийнятно, для
 * паролів і платежів — ні.
 *
 * Без libgcc/libc: пам'ять беремо через TLS_ALLOC/TLS_FREE.
 */

#include <stdint.h>
#include "../../../headers/net_tls.h"

#ifndef TLS_ALLOC                      /* у ядрі — kmalloc/kfree; у хост-тестах задаються з командного рядка */
#include "../../../headers/memory.h"
#define TLS_ALLOC(n) kmalloc(n)
#define TLS_FREE(p)  kfree(p)
#endif

#define REC_MAX   16640u              /* 16384 + 256 */
#define REC_HDR   5u

static void t_copy(uint8_t *d, const uint8_t *s, uint32_t n) { for (uint32_t i = 0; i < n; i++) d[i] = s[i]; }
static void t_zero(void *p, uint32_t n) { uint8_t *d = (uint8_t *)p; for (uint32_t i = 0; i < n; i++) d[i] = 0; }
static int  t_ct_eq(const uint8_t *a, const uint8_t *b, uint32_t n) { uint8_t d = 0; for (uint32_t i = 0; i < n; i++) d |= (uint8_t)(a[i] ^ b[i]); return d == 0; }

static const uint8_t HRR_RANDOM[32] = {
    0xcf, 0x21, 0xad, 0x74, 0xe5, 0x9a, 0x61, 0x11, 0xbe, 0x1d, 0x8c, 0x02, 0x1e, 0x65, 0xb8, 0x91,
    0xc2, 0xa2, 0x11, 0x16, 0x7a, 0xbb, 0x8c, 0x5e, 0x07, 0x9e, 0x09, 0xe2, 0xc8, 0xa8, 0x33, 0x9c };

/* ---------- ключі ---------- */

static void derive_keys(gcm_t *g, uint8_t iv[12], const uint8_t secret[32]) {
    uint8_t key[16];
    hkdf_expand_label(secret, "key", 0, 0, key, 16);
    hkdf_expand_label(secret, "iv", 0, 0, iv, 12);
    gcm_init(g, key);
}

static void make_nonce(uint8_t nonce[12], const uint8_t iv[12], const uint32_t seq[2]) {
    t_copy(nonce, iv, 12);
    nonce[4] ^= (uint8_t)(seq[1] >> 24); nonce[5] ^= (uint8_t)(seq[1] >> 16); nonce[6] ^= (uint8_t)(seq[1] >> 8); nonce[7] ^= (uint8_t)seq[1];
    nonce[8] ^= (uint8_t)(seq[0] >> 24); nonce[9] ^= (uint8_t)(seq[0] >> 16); nonce[10] ^= (uint8_t)(seq[0] >> 8); nonce[11] ^= (uint8_t)seq[0];
}
/* seq[1] — старші 32 біти, seq[0] — молодші */
static void seq_inc(uint32_t seq[2]) { if (++seq[0] == 0) seq[1]++; }

static void th_update(tls_t *t, const uint8_t *p, uint32_t n) { sha256_update(&t->th, p, n); }
static void th_get(tls_t *t, uint8_t out[32]) { sha256_t c; sha256_clone(&c, &t->th); sha256_final(&c, out); }

/* ---------- вихідні записи ---------- */

static int raw_send(tls_t *t, const uint8_t *data, uint32_t len) {
    return t->io.send(t->io.ctx, data, len) < 0 ? TLS_E_IO : TLS_OK;
}

static int send_record(tls_t *t, uint8_t type, const uint8_t *data, uint32_t len) {
    uint8_t *w = t->wbuf;
    if (!t->wr_enc) {
        w[0] = type; w[1] = 0x03; w[2] = (type == 22 && t->phase == 0) ? 0x01 : 0x03;
        w[3] = (uint8_t)(len >> 8); w[4] = (uint8_t)len;
        t_copy(w + REC_HDR, data, len);
        return raw_send(t, w, REC_HDR + len);
    }
    uint32_t inner = len + 1, ctlen = inner + 16;
    w[0] = 23; w[1] = 0x03; w[2] = 0x03; w[3] = (uint8_t)(ctlen >> 8); w[4] = (uint8_t)ctlen;
    t_copy(w + REC_HDR, data, len);
    w[REC_HDR + len] = type;
    uint8_t nonce[12];
    make_nonce(nonce, t->wr_iv, t->wr_seq);
    gcm_seal(&t->wr_gcm, nonce, w, REC_HDR, w + REC_HDR, inner, w + REC_HDR, w + REC_HDR + inner);
    seq_inc(t->wr_seq);
    return raw_send(t, w, REC_HDR + ctlen);
}

/* ---------- вхідні записи ---------- */

static int read_exact(tls_t *t, uint8_t *buf, uint32_t n, uint32_t timeout_ms) {
    uint32_t got = 0;
    while (got < n) {
        int r = t->io.recv(t->io.ctx, buf + got, n - got, timeout_ms);
        if (r > 0) { got += (uint32_t)r; continue; }
        if (r == 0) return TLS_E_IO;
        if (r == -2) return TLS_E_TIMEOUT;
        return TLS_E_IO;
    }
    return TLS_OK;
}

/* читає один запис; *type і [rec+5, +*len) — вміст (розшифрований, якщо ключі вже активні) */
static int read_record(tls_t *t, uint8_t *type, uint32_t *len, uint32_t timeout_ms) {
    uint8_t *r = t->rec;
    for (;;) {
        int rc = read_exact(t, r, REC_HDR, timeout_ms);
        if (rc) return rc;
        uint32_t L = ((uint32_t)r[3] << 8) | r[4];
        if (L > REC_MAX || (r[0] != 20 && r[0] != 21 && r[0] != 22 && r[0] != 23)) return TLS_E_PROTO;
        rc = read_exact(t, r + REC_HDR, L, timeout_ms);
        if (rc) return rc;

        if (r[0] == 20) {                                  /* ChangeCipherSpec (сумісність): ігноруємо */
            if (L != 1 || r[REC_HDR] != 1) return TLS_E_PROTO;
            continue;
        }
        if (!t->rd_enc || r[0] == 21) {
            if (t->rd_enc && r[0] == 21) return TLS_E_PROTO;    /* з ключами alert має бути зашифрований */
            *type = r[0]; *len = L;
            return TLS_OK;
        }
        if (r[0] != 23 || L < 17) return TLS_E_PROTO;
        uint8_t nonce[12];
        make_nonce(nonce, t->rd_iv, t->rd_seq);
        uint32_t clen = L - 16;
        if (gcm_open(&t->rd_gcm, nonce, r, REC_HDR, r + REC_HDR, clen, r + REC_HDR + clen, r + REC_HDR) != 0) return TLS_E_AUTH;
        seq_inc(t->rd_seq);
        while (clen > 0 && r[REC_HDR + clen - 1] == 0) clen--;      /* знімаємо нулі-вирівнювання */
        if (clen == 0) return TLS_E_PROTO;
        *type = r[REC_HDR + clen - 1];
        *len = clen - 1;
        return TLS_OK;
    }
}

/* ---------- рукостискання ---------- */

static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }

static int is_ip_literal(const char *h) {
    int dots = 0;
    for (; *h; h++) { if (*h == '.') dots++; else if (*h < '0' || *h > '9') return 0; }
    return dots == 3;
}

static uint32_t build_client_hello(uint8_t *o, const uint8_t rnd[32], const uint8_t sid[32], const uint8_t pub[32], const char *host) {
    uint32_t n = 0;
    o[n++] = 1; o[n++] = 0; o[n++] = 0; o[n++] = 0;                  /* заголовок: тип 1, довжину допишемо */
    o[n++] = 0x03; o[n++] = 0x03;
    t_copy(o + n, rnd, 32); n += 32;
    o[n++] = 32; t_copy(o + n, sid, 32); n += 32;
    put16(o + n, 2); n += 2; o[n++] = 0x13; o[n++] = 0x01;           /* TLS_AES_128_GCM_SHA256 */
    o[n++] = 1; o[n++] = 0;                                          /* без стиснення */
    uint32_t ext_len_pos = n; n += 2;
    uint32_t ext_start = n;

    if (host && !is_ip_literal(host)) {                              /* server_name */
        uint32_t hl = 0; while (host[hl]) hl++;
        put16(o + n, 0); n += 2;
        put16(o + n, hl + 5); n += 2;
        put16(o + n, hl + 3); n += 2;
        o[n++] = 0; put16(o + n, hl); n += 2;
        t_copy(o + n, (const uint8_t *)host, hl); n += hl;
    }
    put16(o + n, 10); n += 2; put16(o + n, 4); n += 2; put16(o + n, 2); n += 2; put16(o + n, 0x001d); n += 2;       /* supported_groups: x25519 */
    {
        static const uint16_t algs[] = { 0x0403, 0x0804, 0x0401, 0x0503, 0x0805, 0x0501, 0x0806, 0x0601, 0x0807, 0x0203, 0x0201 };
        uint32_t cnt = sizeof algs / sizeof algs[0];
        put16(o + n, 13); n += 2; put16(o + n, cnt * 2 + 2); n += 2; put16(o + n, cnt * 2); n += 2;
        for (uint32_t i = 0; i < cnt; i++) { put16(o + n, algs[i]); n += 2; }
    }
    put16(o + n, 43); n += 2; put16(o + n, 3); n += 2; o[n++] = 2; o[n++] = 0x03; o[n++] = 0x04;                    /* supported_versions: 1.3 */
    put16(o + n, 45); n += 2; put16(o + n, 2); n += 2; o[n++] = 1; o[n++] = 1;                                      /* psk_key_exchange_modes: psk_dhe_ke */
    put16(o + n, 51); n += 2; put16(o + n, 38); n += 2; put16(o + n, 36); n += 2;                                   /* key_share */
    put16(o + n, 0x001d); n += 2; put16(o + n, 32); n += 2; t_copy(o + n, pub, 32); n += 32;

    put16(o + ext_len_pos, n - ext_start);
    uint32_t body = n - 4;
    o[1] = (uint8_t)(body >> 16); o[2] = (uint8_t)(body >> 8); o[3] = (uint8_t)body;
    return n;
}

/* розбір ServerHello; повертає 0 і серверний ключ */
static int parse_server_hello(tls_t *t, const uint8_t *m, uint32_t n, const uint8_t sid[32], uint8_t server_pub[32]) {
    (void)t;
    if (n < 4 || m[0] != 2) return TLS_E_PROTO;
    uint32_t body = ((uint32_t)m[1] << 16) | ((uint32_t)m[2] << 8) | m[3];
    if (body + 4 != n || n < 4 + 2 + 32 + 1) return TLS_E_PROTO;
    const uint8_t *p = m + 4, *end = m + n;
    if (p[0] != 0x03 || p[1] != 0x03) return TLS_E_UNSUPPORTED;
    p += 2;
    int is_hrr = t_ct_eq(p, HRR_RANDOM, 32);
    p += 32;
    uint32_t sl = *p++;
    if (p + sl + 3 > end || sl != 32 || !t_ct_eq(p, sid, 32)) return TLS_E_PROTO;
    p += sl;
    uint32_t suite = ((uint32_t)p[0] << 8) | p[1]; p += 2;
    uint8_t comp = *p++;
    if (is_hrr) return TLS_E_UNSUPPORTED;                           /* HelloRetryRequest не підтримуємо */
    if (comp != 0) return TLS_E_PROTO;
    if (p + 2 > end) return TLS_E_UNSUPPORTED;                       /* без розширень — це не TLS 1.3 */
    uint32_t el = ((uint32_t)p[0] << 8) | p[1]; p += 2;
    if (p + el != end) return TLS_E_PROTO;
    int ver13 = 0, have_key = 0;
    while (p + 4 <= end) {
        uint32_t et = ((uint32_t)p[0] << 8) | p[1], elen = ((uint32_t)p[2] << 8) | p[3];
        p += 4;
        if (p + elen > end) return TLS_E_PROTO;
        if (et == 43) { if (elen == 2 && p[0] == 0x03 && p[1] == 0x04) ver13 = 1; }
        else if (et == 51) {
            if (elen != 36 || p[0] != 0x00 || p[1] != 0x1d || p[2] != 0 || p[3] != 32) return TLS_E_UNSUPPORTED;
            t_copy(server_pub, p + 4, 32); have_key = 1;
        }
        p += elen;
    }
    if (!ver13) return TLS_E_UNSUPPORTED;
    if (suite != 0x1301) return TLS_E_UNSUPPORTED;
    if (!have_key) return TLS_E_PROTO;
    return TLS_OK;
}

/* буферизуємо лише те, що читаємо; EncryptedExtensions, Certificate, CertificateVerify і NewSessionTicket лише хешуємо потоком */
static int hs_buffered_type(uint8_t t) { return t == 13 || t == 20 || t == 24; }

static int hs_complete(tls_t *t) {
    uint8_t ty = t->hs_type;
    if (t->phase == 2) {                                             /* після рукостискання */
        if (ty == 24 && t->hs_len == 1) {                            /* KeyUpdate */
            hkdf_expand_label(t->rd_secret, "traffic upd", 0, 0, t->rd_secret, 32);
            derive_keys(&t->rd_gcm, t->rd_iv, t->rd_secret);
            t->rd_seq[0] = t->rd_seq[1] = 0;
            if (t->hs_body[0] == 1) {
                uint8_t ku[4] = { 24, 0, 0, 1 }, req = 0;
                uint8_t msg[5]; t_copy(msg, ku, 4); msg[4] = req;
                int rc = send_record(t, 22, msg, 5);
                if (rc) return rc;
                hkdf_expand_label(t->wr_secret, "traffic upd", 0, 0, t->wr_secret, 32);
                derive_keys(&t->wr_gcm, t->wr_iv, t->wr_secret);
                t->wr_seq[0] = t->wr_seq[1] = 0;
            }
        }
        return TLS_OK;                                               /* NewSessionTicket та інше — ігноруємо */
    }
    switch (ty) {
    case 8:  if (t->got_ee) return TLS_E_PROTO; t->got_ee = 1; break;
    case 11: if (!t->got_ee || t->got_cert) return TLS_E_PROTO; t->got_cert = 1; break;
    case 15: if (!t->got_cert || t->got_cv) return TLS_E_PROTO; t->got_cv = 1; break;
    case 13: t->cert_req = 1; break;
    case 20: break;
    default: return TLS_E_PROTO;
    }
    if (ty == 13) { th_update(t, t->hs_hdr, 4); th_update(t, t->hs_body, t->hs_len); }      /* буферизований тип, крім Finished: хешуємо тут */
    if (ty != 20) return TLS_OK;

    /* ---- Finished сервера ---- */
    if (!t->got_cert || !t->got_cv || t->hs_len != 32) return TLS_E_PROTO;
    uint8_t th[32], fk[32], want[32];
    th_get(t, th);                                                   /* хеш до Finished */
    hkdf_expand_label(t->s_hs, "finished", 0, 0, fk, 32);
    hmac_sha256(fk, 32, th, 32, want);
    if (!t_ct_eq(want, t->hs_body, 32)) return TLS_E_AUTH;
    th_update(t, t->hs_hdr, 4); th_update(t, t->hs_body, 32);
    th_get(t, th);                                                   /* хеш до Finished сервера включно */

    uint8_t c_ap[32], s_ap[32];
    hkdf_expand_label(t->master, "c ap traffic", th, 32, c_ap, 32);
    hkdf_expand_label(t->master, "s ap traffic", th, 32, s_ap, 32);

    if (t->cert_req) {                                               /* порожній Certificate у відповідь на запит */
        uint8_t m[8] = { 11, 0, 0, 4, 0, 0, 0, 0 };
        int rc = send_record(t, 22, m, 8);
        if (rc) return rc;
        th_update(t, m, 8);                                          /* входить у транскрипт для Finished клієнта (але не для c/s ap) */
    }
    uint8_t cfk[32], verify[32], fin[36], th_cf[32];
    th_get(t, th_cf);
    hkdf_expand_label(t->c_hs, "finished", 0, 0, cfk, 32);
    hmac_sha256(cfk, 32, th_cf, 32, verify);
    fin[0] = 20; fin[1] = 0; fin[2] = 0; fin[3] = 32; t_copy(fin + 4, verify, 32);
    static const uint8_t ccs[6] = { 20, 3, 3, 0, 1, 1 };
    int rc = raw_send(t, ccs, 6);                                    /* сумісність із проміжними вузлами */
    if (rc) return rc;
    rc = send_record(t, 22, fin, 36);
    if (rc) return rc;

    t_copy(t->wr_secret, c_ap, 32); derive_keys(&t->wr_gcm, t->wr_iv, c_ap); t->wr_seq[0] = t->wr_seq[1] = 0;
    t_copy(t->rd_secret, s_ap, 32); derive_keys(&t->rd_gcm, t->rd_iv, s_ap); t->rd_seq[0] = t->rd_seq[1] = 0;
    t->phase = 2;
    return TLS_OK;
}

static int hs_feed(tls_t *t, const uint8_t *p, uint32_t n) {
    while (n) {
        if (t->hs_hdr_n < 4) {
            t->hs_hdr[t->hs_hdr_n++] = *p++; n--;
            if (t->hs_hdr_n < 4) continue;
            t->hs_type = t->hs_hdr[0];
            t->hs_len = ((uint32_t)t->hs_hdr[1] << 16) | ((uint32_t)t->hs_hdr[2] << 8) | t->hs_hdr[3];
            t->hs_got = 0;
            t->hs_buffered = (uint8_t)hs_buffered_type(t->hs_type);
            if (t->hs_buffered && t->hs_len > TLS_HS_BODY_MAX) return TLS_E_PROTO;
            if (!t->hs_buffered && t->phase == 1) th_update(t, t->hs_hdr, 4);
            if (t->hs_len == 0) { int rc = hs_complete(t); t->hs_hdr_n = 0; if (rc) return rc; }
            continue;
        }
        uint32_t take = t->hs_len - t->hs_got;
        if (take > n) take = n;
        if (t->hs_buffered) t_copy(t->hs_body + t->hs_got, p, take);
        else if (t->phase == 1) th_update(t, p, take);
        t->hs_got += take; p += take; n -= take;
        if (t->hs_got == t->hs_len) { int rc = hs_complete(t); t->hs_hdr_n = 0; if (rc) return rc; }
    }
    return TLS_OK;
}

static int fail(tls_t *t, int code) { t->err = code; return code; }

int tls_connect(tls_t *t, const tls_io_t *io, const char *host, uint32_t timeout_ms) {
    t_zero(t, sizeof *t);
    t->io = *io;
    t->rec = (uint8_t *)TLS_ALLOC(REC_HDR + REC_MAX);
    t->wbuf = (uint8_t *)TLS_ALLOC(REC_HDR + REC_MAX);
    if (!t->rec || !t->wbuf) { tls_close(t); return TLS_E_MEM; }

    uint8_t rnd[32], sid[32], priv[32], pub[32], hello[512];
    net_random(rnd, 32); net_random(sid, 32); net_random(priv, 32);
    x25519_base(pub, priv);
    uint32_t hl = build_client_hello(hello, rnd, sid, pub, host);

    sha256_init(&t->th);
    th_update(t, hello, hl);
    t->phase = 0;
    int rc = send_record(t, 22, hello, hl);
    if (rc) return fail(t, rc);
    t->phase = 1;

    /* --- ServerHello (відкритий запис) --- */
    uint8_t type; uint32_t len;
    rc = read_record(t, &type, &len, timeout_ms);
    if (rc) return fail(t, rc);
    if (type == 21) { t->alert = len >= 2 ? t->rec[REC_HDR + 1] : 0; return fail(t, TLS_E_ALERT); }
    if (type != 22) return fail(t, TLS_E_PROTO);
    uint8_t spub[32];
    rc = parse_server_hello(t, t->rec + REC_HDR, len, sid, spub);
    if (rc) return fail(t, rc);
    th_update(t, t->rec + REC_HDR, len);

    uint8_t shared[32];
    x25519(shared, priv, spub);
    {   uint8_t acc = 0; for (int i = 0; i < 32; i++) acc |= shared[i]; if (!acc) return fail(t, TLS_E_PROTO); }

    /* --- ключі рукостискання --- */
    uint8_t zeros[32], early[32], empty_hash[32], derived[32], hs[32], th[32];
    t_zero(zeros, 32);
    { sha256_t c; sha256_init(&c); sha256_final(&c, empty_hash); }
    hkdf_extract(zeros, 32, zeros, 32, early);
    hkdf_expand_label(early, "derived", empty_hash, 32, derived, 32);
    hkdf_extract(derived, 32, shared, 32, hs);
    th_get(t, th);
    hkdf_expand_label(hs, "c hs traffic", th, 32, t->c_hs, 32);
    hkdf_expand_label(hs, "s hs traffic", th, 32, t->s_hs, 32);
    hkdf_expand_label(hs, "derived", empty_hash, 32, derived, 32);
    hkdf_extract(derived, 32, zeros, 32, t->master);
    derive_keys(&t->rd_gcm, t->rd_iv, t->s_hs); t->rd_enc = 1; t->rd_seq[0] = t->rd_seq[1] = 0;
    derive_keys(&t->wr_gcm, t->wr_iv, t->c_hs); t->wr_enc = 1; t->wr_seq[0] = t->wr_seq[1] = 0;
    t_zero(priv, 32); t_zero(shared, 32);

    /* --- зашифровані повідомлення сервера до Finished --- */
    while (t->phase == 1) {
        rc = read_record(t, &type, &len, timeout_ms);
        if (rc) return fail(t, rc);
        if (type == 21) { t->alert = len >= 2 ? t->rec[REC_HDR + 1] : 0; return fail(t, TLS_E_ALERT); }
        if (type != 22) return fail(t, TLS_E_PROTO);
        rc = hs_feed(t, t->rec + REC_HDR, len);
        if (rc) return fail(t, rc);
    }
    return TLS_OK;
}

int tls_write(tls_t *t, const uint8_t *data, uint32_t len) {
    if (t->phase != 2 || t->err) return t->err ? t->err : TLS_E_IO;
    uint32_t sent = 0;
    while (sent < len) {
        uint32_t n = len - sent;
        if (n > 16384) n = 16384;
        int rc = send_record(t, 23, data + sent, n);
        if (rc) return fail(t, rc);
        sent += n;
    }
    return (int)len;
}

int tls_read(tls_t *t, uint8_t *buf, uint32_t max, uint32_t timeout_ms) {
    if (t->phase != 2) return TLS_E_IO;
    for (;;) {
        if (t->app_pos < t->app_len) {
            uint32_t n = t->app_len - t->app_pos;
            if (n > max) n = max;
            t_copy(buf, t->rec + REC_HDR + t->app_pos, n);
            t->app_pos += n;
            return (int)n;
        }
        if (t->eof) return 0;
        if (t->err) return t->err;
        uint8_t type; uint32_t len;
        int rc = read_record(t, &type, &len, timeout_ms);
        if (rc) {
            if (rc == TLS_E_IO) { t->eof = 1; return 0; }          /* сервер закрив без close_notify: вважаємо кінцем */
            if (rc != TLS_E_TIMEOUT) t->err = rc;
            return rc;
        }
        if (type == 23) { t->app_pos = 0; t->app_len = len; continue; }
        if (type == 21) {
            if (len >= 2 && t->rec[REC_HDR + 1] == 0) { t->eof = 1; return 0; }        /* close_notify */
            t->alert = len >= 2 ? t->rec[REC_HDR + 1] : 0;
            return fail(t, TLS_E_ALERT);
        }
        if (type == 22) { rc = hs_feed(t, t->rec + REC_HDR, len); if (rc) return fail(t, rc); continue; }
        return fail(t, TLS_E_PROTO);
    }
}

void tls_close(tls_t *t) {
    if (t->phase == 2 && !t->err && t->wbuf) {
        uint8_t al[2] = { 1, 0 };                                    /* warning / close_notify */
        send_record(t, 21, al, 2);
    }
    if (t->rec) TLS_FREE(t->rec);
    if (t->wbuf) TLS_FREE(t->wbuf);
    t->rec = 0; t->wbuf = 0; t->phase = 0;
    t_zero(&t->rd_gcm, sizeof t->rd_gcm); t_zero(&t->wr_gcm, sizeof t->wr_gcm);
    t_zero(t->rd_secret, 32); t_zero(t->wr_secret, 32); t_zero(t->c_hs, 32); t_zero(t->s_hs, 32); t_zero(t->master, 32);
}

const char *tls_strerror(int code, int alert) {
    switch (code) {
    case TLS_OK: return "ok";
    case TLS_E_IO: return "connection lost during the secure handshake";
    case TLS_E_TIMEOUT: return "the server did not answer the secure handshake in time";
    case TLS_E_PROTO: return "the server broke the TLS protocol";
    case TLS_E_UNSUPPORTED: return "the server does not support TLS 1.3 (AES-128-GCM with X25519)";
    case TLS_E_AUTH: return "secure handshake check failed (bad Finished or record)";
    case TLS_E_MEM: return "not enough memory for TLS";
    case TLS_E_ALERT:
        switch (alert) {
        case 40: return "the server refused the handshake (handshake_failure)";
        case 70: return "the server requires a newer TLS version (protocol_version)";
        case 71: return "the server needs stronger ciphers (insufficient_security)";
        case 112: return "the server does not know this host name (unrecognized_name)";
        default: return "the server sent a TLS alert";
        }
    }
    return "TLS error";
}