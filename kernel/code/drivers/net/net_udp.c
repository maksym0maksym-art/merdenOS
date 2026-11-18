/*
 * UDP + DHCP-клієнт + DNS-резолвер (A-записи).
 * Без libgcc: ніякого 64-бітного ділення, усе на 32-бітних числах.
 */

#include <stdint.h>
#include <stddef.h>

#include "net.h"
#include "netdev.h"
#include "../../../headers/klog.h"
#include "../../../headers/schluder.h"

/* ---------- утиліти ---------- */

static uint16_t get16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static uint32_t get32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}
static void mcopy(uint8_t *d, const uint8_t *s, uint32_t n) { for (uint32_t i = 0; i < n; i++) d[i] = s[i]; }
static void mzero(uint8_t *d, uint32_t n) { for (uint32_t i = 0; i < n; i++) d[i] = 0; }
static int  meq(const uint8_t *a, const uint8_t *b, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) if (a[i] != b[i]) return 0;
    return 1;
}
static uint32_t now_ms(void) { return klog_uptime_ms(); }

static char lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }

int net_parse_ip(const char *s, uint32_t *out)
{
    uint32_t ip = 0;
    for (int part = 0; part < 4; part++) {
        if (*s < '0' || *s > '9') return 0;
        uint32_t v = 0;
        int digits = 0;
        while (*s >= '0' && *s <= '9') {
            v = v * 10 + (uint32_t)(*s - '0');
            if (v > 255 || ++digits > 3) return 0;
            s++;
        }
        ip = (ip << 8) | v;
        if (part < 3) { if (*s != '.') return 0; s++; }
    }
    if (*s != 0) return 0;
    *out = ip;
    return 1;
}

/* ================= UDP ================= */

#define UDP_MAX_BINDS 8
typedef struct { uint16_t port; net_udp_fn fn; } udp_bind_t;
static udp_bind_t udp_binds[UDP_MAX_BINDS];
static uint8_t udp_buf[1500];

/* контрольна сума UDP з псевдозаголовком; 0 у результаті = пакет цілий */
static uint16_t udp_sum(uint32_t src, uint32_t dst, const uint8_t *udp, uint32_t len)
{
    uint32_t s = 0;
    s += (src >> 16) & 0xFFFFu; s += src & 0xFFFFu;
    s += (dst >> 16) & 0xFFFFu; s += dst & 0xFFFFu;
    s += 17;
    s += len;
    while (len > 1) { s += ((uint32_t)udp[0] << 8) | udp[1]; udp += 2; len -= 2; }
    if (len) s += (uint32_t)udp[0] << 8;
    while (s >> 16) s = (s & 0xFFFFu) + (s >> 16);
    return (uint16_t)~s;
}

int net_udp_bind(uint16_t port, net_udp_fn fn)
{
    for (int i = 0; i < UDP_MAX_BINDS; i++)
        if (udp_binds[i].fn && udp_binds[i].port == port) { udp_binds[i].fn = fn; return 0; }
    for (int i = 0; i < UDP_MAX_BINDS; i++)
        if (!udp_binds[i].fn) { udp_binds[i].port = port; udp_binds[i].fn = fn; return 0; }
    return -1;
}

void net_udp_unbind(uint16_t port)
{
    for (int i = 0; i < UDP_MAX_BINDS; i++)
        if (udp_binds[i].fn && udp_binds[i].port == port) udp_binds[i].fn = 0;
}

int net_udp_send(uint32_t dst_ip, uint16_t sport, uint16_t dport, const uint8_t *data, uint32_t len)
{
    if (len > 1472) return -1;

    put16(udp_buf, sport);
    put16(udp_buf + 2, dport);
    put16(udp_buf + 4, (uint16_t)(8 + len));
    put16(udp_buf + 6, 0);
    mcopy(udp_buf + 8, data, len);

    uint16_t c = udp_sum(net_get_ip(), dst_ip, udp_buf, 8 + len);
    put16(udp_buf + 6, c == 0 ? 0xFFFFu : c);

    return net_ip_send(dst_ip, 17, udp_buf, 8 + len);
}

static void udp_rx(uint32_t src, uint32_t dst, const uint8_t *p, uint32_t len)
{
    if (len < 8) return;
    uint32_t ulen = get16(p + 4);
    if (ulen < 8 || ulen > len) return;
    if (get16(p + 6) != 0 && udp_sum(src, dst, p, ulen) != 0) return;   /* биту суму відкидаємо */

    uint16_t dport = get16(p + 2);
    for (int i = 0; i < UDP_MAX_BINDS; i++) {
        if (udp_binds[i].fn && udp_binds[i].port == dport) {
            udp_binds[i].fn(src, get16(p), p + 8, ulen - 8);
            return;
        }
    }
}

void net_udp_init(void) { net_register_proto(17, udp_rx); }

/* ================= DHCP ================= */

#define DHCP_MAGIC 0x63825363u

static volatile int dhcp_state;          /* 0 чекаємо OFFER, 1 є OFFER, 2 чекаємо ACK, 3 ACK, 4 NAK */
static uint32_t dhcp_xid, dhcp_offer_ip, dhcp_server;
static uint32_t dhcp_mask, dhcp_gw, dhcp_dns;

static void dhcp_rx(uint32_t src, uint16_t sport, const uint8_t *d, uint32_t len)
{
    (void)sport;
    if (len < 240 || d[0] != 2) return;                    /* BOOTREPLY */
    if (get32(d + 4) != dhcp_xid) return;
    if (!meq(d + 28, net_get_mac(), 6)) return;
    if (get32(d + 236) != DHCP_MAGIC) return;

    uint32_t yi = get32(d + 16);
    uint8_t type = 0;
    uint32_t mask = 0, gw = 0, dns = 0, sid = 0;

    const uint8_t *o = d + 240, *end = d + len;
    while (o < end) {
        uint8_t code = *o++;
        if (code == 0) continue;
        if (code == 255) break;
        if (o >= end) break;
        uint8_t l = *o++;
        if (o + l > end) break;
        switch (code) {
            case 53: if (l >= 1) type = o[0]; break;
            case 1:  if (l >= 4) mask = get32(o); break;
            case 3:  if (l >= 4) gw   = get32(o); break;
            case 6:  if (l >= 4) dns  = get32(o); break;
            case 54: if (l >= 4) sid  = get32(o); break;
            default: break;
        }
        o += l;
    }

    if (type == 2 && dhcp_state == 0) {                    /* OFFER */
        dhcp_offer_ip = yi;
        dhcp_server = sid ? sid : src;
        dhcp_state = 1;
    } else if (type == 5 && dhcp_state == 2) {             /* ACK */
        dhcp_offer_ip = yi;
        dhcp_mask = mask; dhcp_gw = gw; dhcp_dns = dns;
        dhcp_state = 3;
    } else if (type == 6 && dhcp_state == 2) {             /* NAK */
        dhcp_state = 4;
    }
}

static int dhcp_send(uint8_t type)
{
    uint8_t m[300];
    mzero(m, sizeof m);
    m[0] = 1; m[1] = 1; m[2] = 6; m[3] = 0;                /* BOOTREQUEST, Ethernet, hlen 6 */
    put32(m + 4, dhcp_xid);
    put16(m + 10, 0x8000);                                 /* просимо відповідь broadcast-ом */
    mcopy(m + 28, net_get_mac(), 6);
    put32(m + 236, DHCP_MAGIC);

    uint8_t *o = m + 240;
    *o++ = 53; *o++ = 1; *o++ = type;
    if (type == 3) {                                       /* REQUEST: яку адресу і в якого сервера */
        *o++ = 50; *o++ = 4; put32(o, dhcp_offer_ip); o += 4;
        *o++ = 54; *o++ = 4; put32(o, dhcp_server);   o += 4;
    }
    *o++ = 55; *o++ = 4; *o++ = 1; *o++ = 3; *o++ = 6; *o++ = 51;   /* маска, шлюз, DNS, оренда */
    *o++ = 255;

    return net_udp_send(0xFFFFFFFFu, 68, 67, m, sizeof m);
}

static int dhcp_wait(int want, uint32_t ms)
{
    uint32_t t0 = now_ms();
    while ((uint32_t)(now_ms() - t0) < ms) {
        netdev_poll_all();
        if (dhcp_state == want || dhcp_state == 4) break;
        sched_yield();
    }
    return dhcp_state == want;
}

int net_dhcp(void)
{
    if (!net_ready()) return -1;

    uint32_t old_ip = net_get_ip(), old_mask = net_get_mask(), old_gw = net_get_gw(), old_dns = net_get_dns();

    net_set_config(0, 0, 0, 0);                            /* без адреси: джерело 0.0.0.0, як вимагає DHCP */
    net_udp_bind(68, dhcp_rx);
    dhcp_xid = 0x4D440000u ^ now_ms();

    for (int attempt = 0; attempt < 3; attempt++) {
        dhcp_state = 0;
        if (dhcp_send(1) != 0) continue;                   /* DISCOVER */
        if (!dhcp_wait(1, 1500)) continue;                 /* чекаємо OFFER */

        dhcp_state = 2;
        if (dhcp_send(3) != 0) continue;                   /* REQUEST */
        if (!dhcp_wait(3, 1500)) continue;                 /* чекаємо ACK */

        uint32_t mask = dhcp_mask ? dhcp_mask : NET_IP(255, 255, 255, 0);
        uint32_t dns  = dhcp_dns ? dhcp_dns : dhcp_gw;
        net_set_config(dhcp_offer_ip, mask, dhcp_gw, dns);
        net_udp_unbind(68);
        return 0;
    }

    net_udp_unbind(68);
    net_set_config(old_ip, old_mask, old_gw, old_dns);     /* не вийшло — повертаємо як було */
    return -1;
}

/* ================= DNS ================= */

#define DNS_CACHE_N   8
#define DNS_TTL_MS    300000u
typedef struct { char name[64]; uint32_t ip; uint32_t t; uint8_t valid; } dns_entry_t;
static dns_entry_t dns_cache[DNS_CACHE_N];
static int dns_cache_next;

static volatile int dns_got;
static uint16_t dns_id;
static uint32_t dns_ip;
static int dns_rcode;

static int name_eq(const char *a, const char *b)
{
    while (*a && *b) { if (lower(*a) != lower(*b)) return 0; a++; b++; }
    return *a == 0 && *b == 0;
}

static int skip_name(const uint8_t *d, uint32_t len, uint32_t *p)
{
    while (*p < len) {
        uint8_t c = d[*p];
        if (c == 0) { (*p)++; return 1; }
        if ((c & 0xC0) == 0xC0) { *p += 2; return *p <= len; }   /* стиснутий покажчик */
        *p += (uint32_t)c + 1;
    }
    return 0;
}

static void dns_rx(uint32_t src, uint16_t sport, const uint8_t *d, uint32_t len)
{
    (void)src; (void)sport;
    if (len < 12 || get16(d) != dns_id) return;
    uint16_t flags = get16(d + 2);
    if (!(flags & 0x8000)) return;                          /* це не відповідь */

    int rcode = flags & 0x0F;
    uint32_t qd = get16(d + 4), an = get16(d + 6);
    uint32_t p = 12;

    if (rcode != 0) { dns_rcode = rcode; dns_ip = 0; dns_got = 1; return; }

    for (uint32_t i = 0; i < qd; i++) {
        if (!skip_name(d, len, &p)) return;
        p += 4;
    }
    for (uint32_t i = 0; i < an; i++) {
        if (!skip_name(d, len, &p)) return;
        if (p + 10 > len) return;
        uint16_t type = get16(d + p), cls = get16(d + p + 2), rdlen = get16(d + p + 8);
        p += 10;
        if (p + rdlen > len) return;
        if (type == 1 && cls == 1 && rdlen == 4) {          /* A-запис (CNAME-и пропускаємо) */
            dns_ip = get32(d + p);
            dns_rcode = 0;
            dns_got = 1;
            return;
        }
        p += rdlen;
    }
    dns_rcode = 3; dns_ip = 0; dns_got = 1;                 /* відповідь без A-записів */
}

int net_dns_resolve(const char *name, uint32_t *out)
{
    if (!name || !*name) return -3;

    uint32_t ip;
    if (net_parse_ip(name, &ip)) { *out = ip; return 0; }

    uint32_t nlen = 0;
    for (const char *s = name; *s; s++, nlen++) {
        char c = *s;
        int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                 c == '-' || c == '.' || c == '_';
        if (!ok || nlen >= 63) return -3;
    }

    for (int i = 0; i < DNS_CACHE_N; i++) {
        if (dns_cache[i].valid && name_eq(dns_cache[i].name, name) &&
            (uint32_t)(now_ms() - dns_cache[i].t) < DNS_TTL_MS) {
            *out = dns_cache[i].ip;
            return 0;
        }
    }

    if (!net_ready()) return -1;
    uint32_t server = net_get_dns();
    if (!server) server = net_get_gw();
    if (!server) return -1;

    uint8_t q[300];
    static uint16_t counter;
    static uint16_t port_rot;
    uint16_t sport = (uint16_t)(49152u + (port_rot++ % 1000u));

    net_udp_bind(sport, dns_rx);

    int result = -1;
    for (int attempt = 0; attempt < 3 && result == -1; attempt++) {
        dns_id = (uint16_t)(now_ms() * 31u + ++counter);
        dns_got = 0;

        put16(q, dns_id);
        put16(q + 2, 0x0100);                               /* стандартний запит, recursion desired */
        put16(q + 4, 1);
        put16(q + 6, 0); put16(q + 8, 0); put16(q + 10, 0);

        uint32_t p = 12;
        const char *s = name;
        int bad = 0;
        while (*s) {
            const char *e = s;
            while (*e && *e != '.') e++;
            uint32_t l = (uint32_t)(e - s);
            if (l == 0 || l > 63) { bad = 1; break; }
            q[p++] = (uint8_t)l;
            while (s < e) q[p++] = (uint8_t)*s++;
            if (*s == '.') s++;
        }
        if (bad) { result = -3; break; }
        q[p++] = 0;
        put16(q + p, 1);                                    /* тип A */
        put16(q + p + 2, 1);                                /* клас IN */
        p += 4;

        if (net_udp_send(server, sport, 53, q, p) != 0) continue;

        uint32_t t0 = now_ms();
        while (!dns_got && (uint32_t)(now_ms() - t0) < 1500) {
            netdev_poll_all();
            sched_yield();
        }
        if (dns_got) result = (dns_rcode == 0 && dns_ip) ? 0 : -2;
    }

    net_udp_unbind(sport);

    if (result == 0) {
        *out = dns_ip;
        dns_entry_t *e = &dns_cache[dns_cache_next];
        dns_cache_next = (dns_cache_next + 1) % DNS_CACHE_N;
        uint32_t i = 0;
        while (name[i] && i < sizeof e->name - 1) { e->name[i] = name[i]; i++; }
        e->name[i] = 0;
        e->ip = dns_ip;
        e->t = now_ms();
        e->valid = 1;
    }
    return result;
}