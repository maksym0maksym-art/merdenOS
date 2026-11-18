#ifndef MERDEN_NET_TLS_H
#define MERDEN_NET_TLS_H

#include <stdint.h>
#include "net_crypto.h"

/* Помилки */
#define TLS_OK            0
#define TLS_E_IO         (-1)     /* з'єднання розірвано */
#define TLS_E_TIMEOUT    (-2)
#define TLS_E_PROTO      (-3)     /* сервер порушив протокол */
#define TLS_E_ALERT      (-4)     /* сервер надіслав alert (код у t->alert) */
#define TLS_E_UNSUPPORTED (-5)    /* сервер без TLS 1.3 / вимагає інші групи чи набір шифрів */
#define TLS_E_AUTH       (-6)     /* Finished або тег запису не збігся */
#define TLS_E_MEM        (-7)

/* Транспорт під TLS: у ядрі — net_tcp_send/recv, на хості — звичайні сокети */
typedef struct {
    int (*send)(void *ctx, const uint8_t *data, uint32_t len);                     /* 0 — ок, <0 — помилка */
    int (*recv)(void *ctx, uint8_t *buf, uint32_t max, uint32_t timeout_ms);       /* >0 байти; 0 — закрито; -2 таймаут; інше <0 */
    void *ctx;
} tls_io_t;

#define TLS_HS_BODY_MAX 4096

typedef struct tls {
    tls_io_t io;
    uint8_t *rec;                 /* вхідний запис: 5 + 16640 */
    uint8_t *wbuf;                /* вихідний запис */
    uint32_t app_pos, app_len;    /* розшифровані дані застосунку лежать у rec+5 */
    int phase;                    /* 0 початок, 1 рукостискання, 2 готово */
    int rd_enc, wr_enc;
    int eof, err, alert;
    gcm_t rd_gcm, wr_gcm;
    uint8_t rd_iv[12], wr_iv[12];
    uint32_t rd_seq[2], wr_seq[2];
    uint8_t rd_secret[32], wr_secret[32];
    uint8_t c_hs[32], s_hs[32], master[32];
    sha256_t th;
    /* розбір повідомлень рукостискання */
    uint8_t hs_hdr[4];
    uint32_t hs_hdr_n, hs_len, hs_got;
    uint8_t hs_type, hs_buffered;
    uint8_t hs_body[TLS_HS_BODY_MAX];
    uint8_t got_ee, got_cert, got_cv, cert_req;
} tls_t;

/* Рукостискання. host — для SNI (для IP-адреси передайте 0). 0 — успіх, <0 — TLS_E_* */
int  tls_connect(tls_t *t, const tls_io_t *io, const char *host, uint32_t timeout_ms);
int  tls_write(tls_t *t, const uint8_t *data, uint32_t len);                         /* len — успіх, <0 — помилка */
int  tls_read(tls_t *t, uint8_t *buf, uint32_t max, uint32_t timeout_ms);            /* >0 байти; 0 — кінець; <0 — помилка */
void tls_close(tls_t *t);
const char *tls_strerror(int code, int alert);

#endif