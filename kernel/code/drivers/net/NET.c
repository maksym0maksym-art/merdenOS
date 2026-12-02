/*
 * Мінімальний мережевий стек MerdenOS: Ethernet -> ARP / IPv4 -> ICMP.
 * Без libgcc: жодного 64-бітного ділення, жодних неявних memcpy/memset.
 */

#include <stdint.h>
#include <stddef.h>

#include "net.h"
#include "netdev.h"
#include "e1000.h"
#include "../../../headers/net_crypto.h"
#include "../../../headers/klog.h"
#include "../../../headers/schluder.h"
#include "../../../headers/i2c_dw.h"          /* i2c_now / i2c_cycles_per_ms: TSC для RTT */

#define ETH_HDR      14
#define ETH_P_IP     0x0800
#define ETH_P_ARP    0x0806

#define IP_PROTO_ICMP 1

/* QEMU user-mode NAT за замовчуванням. DHCP додамо наступним кроком. */
static uint32_t cfg_ip   = NET_IP(10, 0, 2, 15);
static uint32_t cfg_mask = NET_IP(255, 255, 255, 0);
static uint32_t cfg_gw   = NET_IP(10, 0, 2, 2);
static uint32_t cfg_dns  = NET_IP(10, 0, 2, 3);

static struct net_device *nic;
static struct net_device *e1000_nic;
static uint8_t our_mac[6];
static const uint8_t BCAST[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

static net_proto_fn proto_handlers[256];

/* ---------- утиліти ---------- */

static uint32_t now_ms(void) { return klog_uptime_ms(); }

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

static uint16_t checksum(const uint8_t *p, uint32_t len)
{
    uint32_t s = 0;
    while (len > 1) { s += ((uint32_t)p[0] << 8) | p[1]; p += 2; len -= 2; }
    if (len) s += (uint32_t)p[0] << 8;
    while (s >> 16) s = (s & 0xFFFFu) + (s >> 16);
    return (uint16_t)~s;
}

/* ---------- форматування (публічне, для шелла) ---------- */

char *net_fmt_u32(char *d, uint32_t v)
{
    char tmp[11];
    int n = 0;
    if (v == 0) tmp[n++] = '0';
    while (v) { tmp[n++] = (char)('0' + v % 10); v /= 10; }
    while (n) *d++ = tmp[--n];
    *d = 0;
    return d;
}

char *net_fmt_ip(char *d, uint32_t ip)
{
    d = net_fmt_u32(d, (ip >> 24) & 0xFF); *d++ = '.';
    d = net_fmt_u32(d, (ip >> 16) & 0xFF); *d++ = '.';
    d = net_fmt_u32(d, (ip >> 8) & 0xFF);  *d++ = '.';
    d = net_fmt_u32(d, ip & 0xFF);
    return d;
}

char *net_fmt_mac(char *d, const uint8_t *m)
{
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 6; i++) {
        *d++ = hex[m[i] >> 4];
        *d++ = hex[m[i] & 15];
        if (i < 5) *d++ = ':';
    }
    *d = 0;
    return d;
}

static char *put_str(char *d, const char *s)
{
    while (*s) *d++ = *s++;
    *d = 0;
    return d;
}

/* ---------- Ethernet ---------- */

static uint8_t tx_frame[1600];

static int eth_send(const uint8_t *dst_mac, uint16_t type, const uint8_t *payload, uint32_t len)
{
    if (!nic || len > 1500) return NETDEV_ERR_INVALID;

    mcopy(tx_frame, dst_mac, 6);
    mcopy(tx_frame + 6, our_mac, 6);
    put16(tx_frame + 12, type);
    mcopy(tx_frame + ETH_HDR, payload, len);

    uint32_t total = ETH_HDR + len;
    if (total < 60) {                          /* мінімальний кадр Ethernet */
        mzero(tx_frame + total, 60 - total);
        total = 60;
    }
    return netdev_send(nic, tx_frame, total);
}

/* ---------- ARP ---------- */

#define ARP_CACHE_N 8
typedef struct { uint32_t ip; uint8_t mac[6]; uint8_t valid; } arp_entry_t;
static arp_entry_t arp_cache[ARP_CACHE_N];
static int arp_next;

static void arp_learn(uint32_t ip, const uint8_t *mac)
{
    for (int i = 0; i < ARP_CACHE_N; i++)
        if (arp_cache[i].valid && arp_cache[i].ip == ip) { mcopy(arp_cache[i].mac, mac, 6); return; }

    arp_entry_t *e = &arp_cache[arp_next];
    arp_next = (arp_next + 1) % ARP_CACHE_N;
    e->ip = ip;
    mcopy(e->mac, mac, 6);
    e->valid = 1;
}

static int arp_lookup(uint32_t ip, uint8_t *mac)
{
    for (int i = 0; i < ARP_CACHE_N; i++)
        if (arp_cache[i].valid && arp_cache[i].ip == ip) { mcopy(mac, arp_cache[i].mac, 6); return 1; }
    return 0;
}

static void arp_send(uint16_t op, const uint8_t *dst_mac, const uint8_t *target_mac, uint32_t target_ip)
{
    uint8_t p[28];
    put16(p + 0, 1);                 /* Ethernet */
    put16(p + 2, ETH_P_IP);
    p[4] = 6; p[5] = 4;
    put16(p + 6, op);
    mcopy(p + 8, our_mac, 6);
    put32(p + 14, cfg_ip);
    mcopy(p + 18, target_mac, 6);
    put32(p + 24, target_ip);
    eth_send(dst_mac, ETH_P_ARP, p, 28);
}

static void arp_rx(const uint8_t *p, uint32_t len)
{
    if (len < 28) return;
    if (get16(p) != 1 || get16(p + 2) != ETH_P_IP || p[4] != 6 || p[5] != 4) return;

    uint16_t op = get16(p + 6);
    const uint8_t *sha = p + 8;
    uint32_t spa = get32(p + 14);
    uint32_t tpa = get32(p + 24);

    if (spa != 0) arp_learn(spa, sha);

    if (op == 1 && tpa == cfg_ip && cfg_ip != 0)         /* хтось питає про нас */
        arp_send(2, sha, sha, spa);
}

/* Повертає 0, коли MAC знайдено; -1 при таймауті. */
static int arp_resolve(uint32_t ip, uint8_t *mac)
{
    if (arp_lookup(ip, mac)) return 0;

    uint32_t t0 = now_ms();
    uint32_t last = 0;
    int sent = 0;

    while ((uint32_t)(now_ms() - t0) < 1500) {
        uint32_t now = now_ms();
        if (!sent || (uint32_t)(now - last) >= 400) {
            arp_send(1, BCAST, (const uint8_t *)"\0\0\0\0\0\0", ip);
            last = now;
            sent = 1;
        }
        netdev_poll_all();
        if (arp_lookup(ip, mac)) return 0;
        sched_yield();
    }
    return -1;
}

/* ---------- IPv4 ---------- */

static uint16_t ip_ident;
static uint8_t ip_buf[1600];

int net_ip_send(uint32_t dst, uint8_t proto, const uint8_t *payload, uint32_t len)
{
    if (!nic || len > 1480) return -1;

    uint8_t dst_mac[6];
    uint32_t next = dst;

    if (dst == 0xFFFFFFFFu || dst == (cfg_ip | ~cfg_mask)) {
        mcopy(dst_mac, BCAST, 6);
    } else {
        if ((dst & cfg_mask) != (cfg_ip & cfg_mask)) next = cfg_gw;
        if (arp_resolve(next, dst_mac) != 0) return -2;
    }

    uint8_t *h = ip_buf;
    h[0] = 0x45;
    h[1] = 0;
    put16(h + 2, (uint16_t)(20 + len));
    put16(h + 4, ip_ident++);
    put16(h + 6, 0x4000);            /* DF */
    h[8] = 64;
    h[9] = proto;
    put16(h + 10, 0);
    put32(h + 12, cfg_ip);
    put32(h + 16, dst);
    put16(h + 10, checksum(h, 20));
    mcopy(h + 20, payload, len);

    return eth_send(dst_mac, ETH_P_IP, h, 20 + len);
}

void net_register_proto(uint8_t proto, net_proto_fn fn) { proto_handlers[proto] = fn; }

/* ---------- ICMP ---------- */

#define PING_ID 0x4D44               /* "MD" */
static volatile int  ping_waiting;
static volatile int  ping_got;
static uint16_t      ping_seq;
static uint64_t      ping_t0;
static uint32_t      ping_rtt_cycles;
static uint32_t      ping_from;
static uint8_t       icmp_buf[1500];

static void icmp_rx(uint32_t src, const uint8_t *p, uint32_t len)
{
    if (len < 8) return;
    if (checksum(p, len) != 0) return;

    if (p[0] == 8 && p[1] == 0) {                        /* echo request -> відповідь */
        if (len > sizeof(icmp_buf)) return;
        mcopy(icmp_buf, p, len);
        icmp_buf[0] = 0;
        put16(icmp_buf + 2, 0);
        put16(icmp_buf + 2, checksum(icmp_buf, len));
        net_ip_send(src, IP_PROTO_ICMP, icmp_buf, len);
    } else if (p[0] == 0 && p[1] == 0) {                 /* echo reply */
        if (ping_waiting && get16(p + 4) == PING_ID && get16(p + 6) == ping_seq) {
            ping_rtt_cycles = (uint32_t)(i2c_now() - ping_t0);
            ping_from = src;
            ping_got = 1;
        }
    }
}

static void ip_rx(const uint8_t *p, uint32_t len)
{
    if (len < 20 || (p[0] >> 4) != 4) return;
    uint32_t ihl = (uint32_t)(p[0] & 0x0F) * 4;
    if (ihl < 20 || ihl > len) return;
    if (checksum(p, ihl) != 0) return;

    uint32_t total = get16(p + 2);
    if (total < ihl || total > len) return;
    if (get16(p + 6) & 0x3FFF) return;                   /* фрагменти поки не підтримуємо */

    uint32_t src = get32(p + 12);
    uint32_t dst = get32(p + 16);
    if (cfg_ip != 0 && dst != cfg_ip && dst != 0xFFFFFFFFu && dst != (cfg_ip | ~cfg_mask)) return;

    const uint8_t *payload = p + ihl;
    uint32_t plen = total - ihl;
    uint8_t proto = p[9];

    if (proto == IP_PROTO_ICMP) { icmp_rx(src, payload, plen); return; }
    if (proto_handlers[proto]) proto_handlers[proto](src, dst, payload, plen);
}

/* ---------- прийом кадрів ---------- */

static void net_rx(struct net_device *dev, const uint8_t *f, uint32_t len)
{
    (void)dev;
    if (len < ETH_HDR) return;
    {   /* час прибуття пакетів — додаткова ентропія для ключів TLS (на випадок, якщо в ВМ нема RDRAND) */
        static uint32_t ent_n;
        if ((ent_n++ & 7) == 0) {
            uint64_t tsc = i2c_now();
            uint8_t e[10];
            e[0] = (uint8_t)tsc; e[1] = (uint8_t)(tsc >> 8); e[2] = (uint8_t)(tsc >> 16); e[3] = (uint8_t)(tsc >> 24);
            e[4] = (uint8_t)len; e[5] = (uint8_t)(len >> 8); e[6] = f[len - 1]; e[7] = f[len / 2]; e[8] = f[6 + (ent_n & 3)]; e[9] = (uint8_t)ent_n;
            net_random_seed(e, 10);
        }
    }
    if (!meq(f, our_mac, 6) && !meq(f, BCAST, 6)) return;

    uint16_t type = get16(f + 12);
    if (type == ETH_P_ARP) {
        arp_rx(f + ETH_HDR, len - ETH_HDR);
    } else if (type == ETH_P_IP) {
        if (len >= ETH_HDR + 20) {
            uint32_t sip = get32(f + ETH_HDR + 12);
            if (sip != 0 && (sip & cfg_mask) == (cfg_ip & cfg_mask))
                arp_learn(sip, f + 6);                /* відповідь піде без блокуючого ARP */
        }
        ip_rx(f + ETH_HDR, len - ETH_HDR);
    }
}

static void net_task(void)
{
    /* Один раз після старту: спробувати отримати адресу по DHCP (не блокує ядро — це окрема задача). */
    if (net_dhcp() == 0) {
        char b[32];
        net_fmt_ip(b, cfg_ip);
        klog_ok("net: DHCP lease %s", b);
    } else {
        klog_warn("net: DHCP failed, keeping the static IP (use `setip`)");
    }

    for (;;) {
        netdev_poll_all();
        task_sleep_ms(2);
    }
}

/* ---------- ping ---------- */

int net_ping(uint32_t ip, int count, void (*out)(const char *line))
{
    char line[96];
    char *d;
    int received = 0;

    if (!nic) { out("net: no network card"); return 0; }

    d = put_str(line, "PING ");
    d = net_fmt_ip(d, ip);
    d = put_str(d, " 32 bytes of data");
    out(line);

    for (int i = 0; i < count; i++) {
        uint8_t msg[40];
        msg[0] = 8; msg[1] = 0;
        put16(msg + 2, 0);
        put16(msg + 4, PING_ID);
        ping_seq++;
        put16(msg + 6, ping_seq);
        for (int k = 0; k < 32; k++) msg[8 + k] = (uint8_t)('a' + (k % 23));
        put16(msg + 2, checksum(msg, 40));

        ping_got = 0;
        ping_waiting = 1;
        ping_t0 = i2c_now();
        uint32_t t0 = now_ms();

        int rc = net_ip_send(ip, IP_PROTO_ICMP, msg, 40);
        if (rc != 0) {
            ping_waiting = 0;
            d = put_str(line, rc == -2 ? "Destination unreachable (no ARP reply)" : "send failed");
            out(line);
        } else {
            while (!ping_got && (uint32_t)(now_ms() - t0) < 2000) {
                netdev_poll_all();
                sched_yield();
            }
            ping_waiting = 0;

            if (ping_got) {
                received++;
                uint32_t cpm = i2c_cycles_per_ms();
                uint32_t per_us = cpm / 1000;
                if (per_us == 0) per_us = 1;
                uint32_t us = ping_rtt_cycles / per_us;

                d = put_str(line, "Reply from ");
                d = net_fmt_ip(d, ping_from);
                d = put_str(d, ": bytes=32 seq=");
                d = net_fmt_u32(d, i + 1);
                d = put_str(d, " time=");
                d = net_fmt_u32(d, us / 1000);
                *d++ = '.';
                uint32_t frac = us % 1000;
                *d++ = (char)('0' + frac / 100);
                *d++ = (char)('0' + (frac / 10) % 10);
                *d++ = (char)('0' + frac % 10);
                d = put_str(d, " ms");
                out(line);
            } else {
                d = put_str(line, "Request timed out");
                out(line);
            }
        }

        if (i + 1 < count) {                              /* не частіше одного запиту на секунду */
            while ((uint32_t)(now_ms() - t0) < 1000) {
                netdev_poll_all();
                sched_yield();
            }
        }
    }

    d = net_fmt_u32(line, (uint32_t)count);
    d = put_str(d, " sent, ");
    d = net_fmt_u32(d, (uint32_t)received);
    d = put_str(d, " received");
    out(line);
    return received;
}

/* ---------- конфігурація / ініціалізація ---------- */

int net_ready(void) { return nic != 0; }

int net_link_up(void)
{
    if (!nic)
        return 0;

    if (nic == e1000_nic)
        return e1000_link_up();

    return 1;
}

void net_set_config(uint32_t ip, uint32_t mask, uint32_t gw, uint32_t dns)
{
    cfg_ip = ip; cfg_mask = mask; cfg_gw = gw; cfg_dns = dns;
}
uint32_t net_get_ip(void)   { return cfg_ip; }
uint32_t net_get_mask(void) { return cfg_mask; }
uint32_t net_get_gw(void)   { return cfg_gw; }
uint32_t net_get_dns(void)  { return cfg_dns; }
const uint8_t *net_get_mac(void) { return our_mac; }

void net_use_device(struct net_device *dev, int is_usb)
{
    (void)is_usb;

    if (!dev || !dev->registered)
        return;

    nic = dev;

    for (int i = 0; i < 6; i++)
        our_mac[i] = dev->mac[i];

    /* Очищаємо ARP-кеш для нового інтерфейсу */
    for (int i = 0; i < ARP_CACHE_N; i++)
        arp_cache[i].valid = 0;
}

void net_release_device(struct net_device *dev)
{
    if (!dev || nic != dev)
        return;

    nic = e1000_nic;

    if (e1000_nic) {
        for (int i = 0; i < 6; i++)
            our_mac[i] = e1000_nic->mac[i];
    } else {
        for (int i = 0; i < 6; i++)
            our_mac[i] = 0;
    }

    for (int i = 0; i < ARP_CACHE_N; i++)
        arp_cache[i].valid = 0;
}

void net_init(void)
{
    net_udp_init();
    net_tcp_init();
    netdev_set_receive_handler(net_rx);

    int rc = e1000_init();
    if (rc != 0) {
        klog_warn("net: no e1000 network card (code %d)", rc);
        return;
    }

    e1000_nic = e1000_dev();
    nic = e1000_nic;

    if (nic)
        mcopy(our_mac, nic->mac, 6);

    char buf[64];
    net_fmt_mac(buf, our_mac);
    klog_ok("net: eth0 MAC %s, link %s", buf, e1000_link_up() ? "up" : "down");

    net_fmt_ip(buf, cfg_ip);
    klog("net: initial IP %s (DHCP runs in the background)", buf);

    add_tasks(net_task, "net");
}