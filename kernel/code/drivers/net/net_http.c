#include <stdint.h>
#include <stddef.h>

#include "net.h"
#include "../../../headers/net_tls.h"
#include "../../../headers/klog.h"
#include "../../../headers/schluder.h"

/* поточний етап запиту — його показує браузер у рядку статусу */
const char *volatile net_http_stage = "";

#define HTTP_MAX_REDIRECTS 5
#define HTTP_IDLE_MS       8000u        /* скільки чекаємо наступний шматок даних */
#define HTTP_TOTAL_MS      40000u       /* загальний ліміт на один запит */

/* ---------- рядки ---------- */

static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }

static char lc(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }

static int starts_ci(const char *s, const char *prefix)
{
    while (*prefix) { if (lc(*s) != lc(*prefix)) return 0; s++; prefix++; }
    return 1;
}

static int contains_ci(const char *s, const char *needle)
{
    int n = slen(needle);
    for (; *s; s++) if (starts_ci(s, needle)) return 1;
    return n == 0;
}

static void scopy(char *dst, int cap, const char *src)
{
    int i = 0;
    while (src[i] && i < cap - 1) { dst[i] = src[i]; i++; }
    dst[i] = 0;
}

static void scat(char *dst, int cap, const char *src)
{
    int i = slen(dst), j = 0;
    while (src[j] && i < cap - 1) dst[i++] = src[j++];
    dst[i] = 0;
}

/* ---------- сторінка з помилкою ---------- */

static int error_page(char *buf, int cap, const char *title, const char *detail)
{
    buf[0] = 0;
    scat(buf, cap, "<html><head><meta charset='windows-1251'><title>Cannot open page</title></head>"
                   "<body style='font-family:sans-serif;padding:24px;background:#fff6f6'>"
                   "<h1 style='color:#b00020'>Cannot open page</h1><p><b>");
    scat(buf, cap, title);
    scat(buf, cap, "</b></p><p>");
    scat(buf, cap, detail);
    scat(buf, cap, "</p></body></html>");
    return slen(buf);
}

/* ---------- URL ---------- */

typedef struct {
    int  https;
    char host[128];
    uint16_t port;
    char path[512];                       /* завжди починається з '/' */
} url_t;

static int url_parse(const char *u, url_t *o)
{
    if (starts_ci(u, "http://"))       { o->https = 0; u += 7; o->port = 80; }
    else if (starts_ci(u, "https://")) { o->https = 1; u += 8; o->port = 443; }
    else return 0;

    int h = 0;
    while (*u && *u != '/' && *u != ':' && *u != '?' && *u != '#') {
        if (h >= (int)sizeof o->host - 1) return 0;
        o->host[h++] = *u++;
    }
    o->host[h] = 0;
    if (h == 0) return 0;

    if (*u == ':') {
        u++;
        uint32_t p = 0;
        int digits = 0;
        while (*u >= '0' && *u <= '9') { p = p * 10 + (uint32_t)(*u - '0'); u++; digits++; if (p > 65535) return 0; }
        if (digits == 0 || p == 0) return 0;
        o->port = (uint16_t)p;
    }

    int n = 0;
    if (*u != '/') o->path[n++] = '/';                      /* "http://host?x" -> "/?x" */
    while (*u && *u != '#') {
        if (n >= (int)sizeof o->path - 1) return 0;
        o->path[n++] = *u++;
    }
    o->path[n] = 0;
    return 1;
}

/* Location -> повний URL відносно base */
static int url_join(const url_t *base, const char *loc, char *out, int cap)
{
    if (starts_ci(loc, "http://") || starts_ci(loc, "https://")) { scopy(out, cap, loc); return 1; }

    out[0] = 0;
    scat(out, cap, base->https ? "https://" : "http://");

    if (loc[0] == '/' && loc[1] == '/') { scat(out, cap, loc + 2); return 1; }

    scat(out, cap, base->host);
    if ((!base->https && base->port != 80) || (base->https && base->port != 443)) {
        char p[8];
        net_fmt_u32(p, base->port);
        scat(out, cap, ":");
        scat(out, cap, p);
    }

    if (loc[0] == '/') { scat(out, cap, loc); return 1; }

    /* відносний шлях: тека базового шляху + loc */
    static char dir[512];
    scopy(dir, sizeof dir, base->path);
    int n = slen(dir);
    for (int i = 0; i < n; i++) if (dir[i] == '?') { dir[i] = 0; break; }
    n = slen(dir);
    while (n > 0 && dir[n - 1] != '/') n--;
    dir[n] = 0;
    scat(out, cap, dir);
    scat(out, cap, loc);
    return 1;
}

/* ---------- читач з буфером поверх TCP ---------- */

typedef struct {
    int sock;
    tls_t *tls;                           /* != 0 — читаємо через TLS */
    uint8_t b[1460];
    int pos, len;
    int eof;                              /* з'єднання закрито або таймаут */
    int timed_out;
    uint32_t deadline;                    /* загальний ліміт (мс на годиннику ядра) */
} rdr_t;

static int rd_get(rdr_t *r)
{
    if (r->pos >= r->len) {
        if (r->eof) return -1;
        if ((int32_t)(r->deadline - klog_uptime_ms()) <= 0) { r->eof = 1; r->timed_out = 1; return -1; }
        int n = r->tls ? tls_read(r->tls, r->b, sizeof r->b, HTTP_IDLE_MS) : net_tcp_recv(r->sock, r->b, sizeof r->b, HTTP_IDLE_MS);
        if (n <= 0) { r->eof = 1; if (n == -2) r->timed_out = 1; return -1; }
        r->pos = 0;
        r->len = n;
    }
    return r->b[r->pos++];
}

/* читає рядок без CR/LF; повертає довжину або -1 при кінці даних */
static int rd_line(rdr_t *r, char *out, int max)
{
    int n = 0, c;
    for (;;) {
        c = rd_get(r);
        if (c < 0) return n > 0 ? n : -1;
        if (c == '\n') break;
        if (c != '\r' && n < max - 1) out[n++] = (char)c;
    }
    out[n] = 0;
    return n;
}

/* ---------- відправка запиту ---------- */

static int send_all(tls_t *tls, int sock, const char *s)
{
    if (tls) return tls_write(tls, (const uint8_t *)s, (uint32_t)slen(s)) < 0 ? -1 : 0;
    return net_tcp_send(sock, (const uint8_t *)s, (uint32_t)slen(s)) < 0 ? -1 : 0;
}

/* транспорт для TLS поверх нашого TCP */
static int tcp_io_send(void *ctx, const uint8_t *data, uint32_t len) { return net_tcp_send(*(int *)ctx, data, len) < 0 ? -1 : 0; }
static int tcp_io_recv(void *ctx, uint8_t *buf, uint32_t max, uint32_t timeout_ms) { return net_tcp_recv(*(int *)ctx, buf, max, timeout_ms); }

static int send_request(tls_t *tls, int sock, const url_t *u)
{
    static char req[2048];
    req[0] = 0;
    scat(req, sizeof req, "GET ");
    scat(req, sizeof req, u->path);
    scat(req, sizeof req, " HTTP/1.1\r\nHost: ");
    scat(req, sizeof req, u->host);
    if (u->port != (u->https ? 443 : 80)) {
        char p[8];
        net_fmt_u32(p, u->port);
        scat(req, sizeof req, ":");
        scat(req, sizeof req, p);
    }
    scat(req, sizeof req, "\r\nUser-Agent: Mozilla/5.0 (X11; Linux x86_64; rv:128.0) Gecko/20100101 Firefox/128.0 MerdenOS/1.0\r\n"
                          "Accept: text/html,application/xhtml+xml,text/css,*/*;q=0.8\r\n"
                          "Accept-Language: uk-UA,uk;q=0.9,en-US;q=0.7,en;q=0.5\r\n"
                          "Accept-Encoding: identity\r\n"
                          "Connection: close\r\n\r\n");
    return send_all(tls, sock, req);
}

/* ---------- основна функція ---------- */

static int http_get_impl(const char *url, char *buf, int cap)
{
    if (!buf || cap < 2) return -1;
    if (!net_ready())
        return error_page(buf, cap, "No network card", "MerdenOS did not find a supported network card (e1000).");

    static char cur[1024];
    scopy(cur, sizeof cur, url);

    uint32_t deadline = klog_uptime_ms() + HTTP_TOTAL_MS;
    int tls_retry = 0;                        /* перша TLS-помилка часто разова: пробуємо ще раз так само */
    int downgraded = 0;                       /* https не вдався -> один раз пробуємо http:// того ж сайту */

    for (int hop = 0; hop <= HTTP_MAX_REDIRECTS; hop++) {
        static url_t u;
        if (!url_parse(cur, &u))
            return error_page(buf, cap, "Bad address", "The address could not be understood.");

        uint32_t ip;
        net_http_stage = "dns";
        int rc = net_dns_resolve(u.host, &ip);
        if (rc == -2)
            return error_page(buf, cap, "Site not found", "The name could not be found. Check the address.");
        if (rc != 0)
            return error_page(buf, cap, "Name lookup failed",
                              "The DNS server did not answer. Check the network with <code>ifconfig</code> and <code>dhcp</code>.");

        net_http_stage = "tcp";
        int sock = net_tcp_connect(ip, u.port, 7000);
        if (sock == -2)
            return error_page(buf, cap, "Connection refused", "The server is there, but nothing listens on that port.");
        if (sock < 0)
            return error_page(buf, cap, "Connection timed out", "The server did not answer.");

        static tls_t tls;
        tls_t *tp = 0;
        if (u.https) {                                    /* TLS 1.3 поверх щойно відкритого TCP */
            tls_io_t io;
            io.send = tcp_io_send; io.recv = tcp_io_recv; io.ctx = &sock;
            net_http_stage = "tls";
            int trc = tls_connect(&tls, &io, u.host, 10000);
            if (trc != TLS_OK) {
                tls_close(&tls);
                net_tcp_close(sock);
                if (!tls_retry) {
                    tls_retry = 1;
                    task_sleep_ms(200);
                    hop--;                                  /* повтор не рахується як редірект */
                    continue;
                }
                if (!downgraded && u.port == 443) {
                    downgraded = 1;
                    scopy(cur, sizeof cur, "http://");
                    scat(cur, sizeof cur, u.host);
                    scat(cur, sizeof cur, u.path);
                    continue;
                }
                return error_page(buf, cap, "Secure connection failed", tls_strerror(trc, tls.alert));
            }
            tp = &tls;
            tls_retry = 0;
        }
#define HTTP_CLOSE() do { if (tp) tls_close(tp); net_tcp_close(sock); } while (0)

        net_http_stage = "request";
        if (send_request(tp, sock, &u) != 0) {
            HTTP_CLOSE();
            return error_page(buf, cap, "Connection lost", "The request could not be sent.");
        }

        static rdr_t r;
        r.sock = sock; r.tls = tp; r.pos = 0; r.len = 0; r.eof = 0; r.timed_out = 0; r.deadline = deadline;

        /* --- статус і заголовки --- */
        static char line[1024];
        int code = 0;
        int have_len = 0, chunked = 0, gzip = 0;
        uint32_t content_len = 0;
        static char loc[512];
        loc[0] = 0;

        net_http_stage = "headers";
        if (rd_line(&r, line, sizeof line) < 0 || !starts_ci(line, "HTTP/")) {
            HTTP_CLOSE();
            return error_page(buf, cap, r.timed_out ? "No answer" : "Bad answer",
                              r.timed_out ? "The server connected but sent nothing." : "The server did not reply with HTTP.");
        }
        {
            const char *p = line;
            while (*p && *p != ' ') p++;
            while (*p == ' ') p++;
            while (*p >= '0' && *p <= '9') { code = code * 10 + (*p - '0'); p++; }
        }

        for (;;) {
            int n = rd_line(&r, line, sizeof line);
            if (n < 0) break;
            if (n == 0) break;                                /* порожній рядок — кінець заголовків */

            if (starts_ci(line, "content-length:")) {
                const char *p = line + 15;
                while (*p == ' ') p++;
                content_len = 0;
                while (*p >= '0' && *p <= '9') { content_len = content_len * 10 + (uint32_t)(*p - '0'); p++; }
                have_len = 1;
            } else if (starts_ci(line, "transfer-encoding:")) {
                if (contains_ci(line + 18, "chunked")) chunked = 1;
            } else if (starts_ci(line, "content-encoding:")) {
                if (!contains_ci(line + 17, "identity")) gzip = 1;
            } else if (starts_ci(line, "location:")) {
                const char *p = line + 9;
                while (*p == ' ') p++;
                scopy(loc, sizeof loc, p);
            }
        }

        /* --- редірект --- */
        if ((code == 301 || code == 302 || code == 303 || code == 307 || code == 308) && loc[0]) {
            HTTP_CLOSE();
            static char next[1024];
            url_join(&u, loc, next, sizeof next);
            scopy(cur, sizeof cur, next);
            continue;
        }

        if (gzip) {
            HTTP_CLOSE();
            return error_page(buf, cap, "Compressed page", "The server sent a compressed answer, which MerdenOS cannot read yet.");
        }

        /* --- тіло --- */
        net_http_stage = "body";
        int out = 0;
        int limit = cap - 1;

        if (chunked) {
            for (;;) {
                int n = rd_line(&r, line, sizeof line);
                if (n < 0) break;
                if (n == 0) continue;                         /* порожній рядок після попереднього шматка */
                uint32_t size = 0;
                const char *p = line;
                for (;; p++) {
                    char ch = lc(*p);
                    if (ch >= '0' && ch <= '9') size = size * 16 + (uint32_t)(ch - '0');
                    else if (ch >= 'a' && ch <= 'f') size = size * 16 + (uint32_t)(ch - 'a' + 10);
                    else break;
                }
                if (size == 0) break;                         /* останній шматок */
                for (uint32_t i = 0; i < size; i++) {
                    int c = rd_get(&r);
                    if (c < 0) break;
                    if (out < limit) buf[out++] = (char)c;
                }
                if (r.eof && r.pos >= r.len) break;
            }
        } else if (have_len) {
            for (uint32_t i = 0; i < content_len; i++) {
                int c = rd_get(&r);
                if (c < 0) break;
                if (out < limit) buf[out++] = (char)c;
            }
        } else {
            for (;;) {
                int c = rd_get(&r);
                if (c < 0) break;
                if (out < limit) buf[out++] = (char)c;
            }
        }
        buf[out] = 0;
        net_http_stage = "done";
        HTTP_CLOSE();

        if (out == 0 && r.timed_out)
            return error_page(buf, cap, "No answer", "The server connected but the page did not arrive in time.");

        if (out == 0 && code >= 400) {
            char num[12];
            net_fmt_u32(num, (uint32_t)code);
            char msg[64];
            msg[0] = 0;
            scat(msg, sizeof msg, "The server answered with error ");
            scat(msg, sizeof msg, num);
            scat(msg, sizeof msg, ".");
            return error_page(buf, cap, "The page is not available", msg);
        }
        return out;
    }

    return error_page(buf, cap, "Too many redirects", "The address keeps sending you elsewhere.");
}

/* Усередині — статичні буфери (cur, u, tls, req), тож паралельні виклики псують один одного: пускаємо по одному. */
static volatile int http_lock;

int net_http_get(const char *url, char *buf, int cap)
{
    uint32_t t0 = klog_uptime_ms();
    while (http_lock && (int32_t)(klog_uptime_ms() - t0) < 40000) task_sleep_ms(20);
    http_lock = 1;
    int r = http_get_impl(url, buf, cap);
    http_lock = 0;
    return r;
}