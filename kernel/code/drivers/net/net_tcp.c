/*
 * TCP-клієнт для MerdenOS (до 4 одночасних з'єднань).
 *
 * Що вміє: триетапне рукостискання (з повтором SYN), прийом даних по порядку
 * в кільцевий буфер 32 КБ із чесним вікном, відправку «зупинись-і-чекай» з
 * повторними передачами, обробку FIN/RST, закриття.
 * Чого немає (поки не потрібно клієнту HTTP): прийом сегментів не по порядку,
 * керування перевантаженням, TIME_WAIT, SACK, масштабування вікна.
 *
 * Без libgcc: ніякого 64-бітного ділення.
 */

#include <stdint.h>
#include <stddef.h>

#include "net.h"
#include "netdev.h"
#include "../../../headers/klog.h"
#include "../../../headers/schluder.h"
#include "../../../headers/memory.h"

#define TCP_MAX_CONN 4
#define TCP_RXBUF    32768u                  /* степінь двійки: індекс кільця — через маску */
#define TCP_MSS      1460u

#define F_FIN 0x01
#define F_SYN 0x02
#define F_RST 0x04
#define F_PSH 0x08
#define F_ACK 0x10

typedef struct {
    uint8_t  used;
    uint8_t  established;
    uint8_t  fin_sent, fin_acked, fin_rcvd, reset;
    uint32_t rip;
    uint16_t rport, lport;
    uint32_t snd_una, snd_nxt, rcv_nxt;
    uint16_t peer_mss;
    uint16_t last_win;
    uint8_t *rx;
    uint32_t rx_head, rx_count;
} tcb_t;

static tcb_t tcbs[TCP_MAX_CONN];
static uint8_t tcp_buf[1600];
static int tx_busy;                          /* захист від повторного входу в передачу (див. tcp_xmit) */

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
static uint32_t now_ms(void) { return klog_uptime_ms(); }

/* порівняння номерів послідовності з урахуванням переповнення */
static int seq_lt(uint32_t a, uint32_t b) { return (int32_t)(a - b) < 0; }
static int seq_le(uint32_t a, uint32_t b) { return (int32_t)(a - b) <= 0; }

static uint16_t tcp_sum(uint32_t src, uint32_t dst, const uint8_t *seg, uint32_t len)
{
    uint32_t s = 0;
    s += (src >> 16) & 0xFFFFu; s += src & 0xFFFFu;
    s += (dst >> 16) & 0xFFFFu; s += dst & 0xFFFFu;
    s += 6;
    s += len;
    while (len > 1) { s += ((uint32_t)seg[0] << 8) | seg[1]; seg += 2; len -= 2; }
    if (len) s += (uint32_t)seg[0] << 8;
    while (s >> 16) s = (s & 0xFFFFu) + (s >> 16);
    return (uint16_t)~s;
}

static uint32_t rx_free(const tcb_t *c) { return TCP_RXBUF - c->rx_count; }

/* ---------- передача сегмента ---------- */

/*
 * Якщо під час нашої передачі (net_ip_send може чекати ARP і опитувати карту)
 * приходить пакет і хоче відповісти ACK-ом, то ця вкладена відповідь відкидається:
 * вона зіпсувала б спільний буфер. Втрата ACK-а нешкідлива — друга сторона повторить.
 */
static int tcp_xmit(tcb_t *c, uint8_t flags, const uint8_t *data, uint32_t len, uint32_t seq)
{
    if (tx_busy) return -1;

    uint32_t hlen = 20;
    uint8_t *h = tcp_buf;

    put16(h, c->lport);
    put16(h + 2, c->rport);
    put32(h + 4, seq);
    put32(h + 8, (flags & F_ACK) ? c->rcv_nxt : 0);

    if (flags & F_SYN) {                                    /* опція MSS */
        h[20] = 2; h[21] = 4; put16(h + 22, TCP_MSS);
        hlen = 24;
    }
    h[12] = (uint8_t)((hlen / 4) << 4);
    h[13] = flags;

    uint32_t free_space = rx_free(c);
    uint16_t win = (uint16_t)(free_space > 65535u ? 65535u : free_space);
    c->last_win = win;
    put16(h + 14, win);
    put16(h + 16, 0);
    put16(h + 18, 0);

    for (uint32_t i = 0; i < len; i++) h[hlen + i] = data[i];

    put16(h + 16, tcp_sum(net_get_ip(), c->rip, h, hlen + len));

    tx_busy = 1;
    int rc = net_ip_send(c->rip, 6, h, hlen + len);
    tx_busy = 0;
    return rc;
}

static void tcp_ack(tcb_t *c) { tcp_xmit(c, F_ACK, 0, 0, c->snd_nxt); }

/* RST у відповідь на сегмент для з'єднання, якого в нас немає */
static void tcp_reply_rst(uint32_t rip, uint16_t rport, uint16_t lport,
                          uint8_t in_flags, uint32_t in_seq, uint32_t in_ack, uint32_t in_len)
{
    if (tx_busy) return;
    uint8_t *h = tcp_buf;
    uint8_t flags;
    uint32_t seq, ack;

    if (in_flags & F_ACK) { flags = F_RST; seq = in_ack; ack = 0; }
    else {
        flags = F_RST | F_ACK; seq = 0;
        ack = in_seq + in_len + ((in_flags & F_SYN) ? 1u : 0u) + ((in_flags & F_FIN) ? 1u : 0u);
    }

    put16(h, lport); put16(h + 2, rport);
    put32(h + 4, seq); put32(h + 8, ack);
    h[12] = 5 << 4; h[13] = flags;
    put16(h + 14, 0); put16(h + 16, 0); put16(h + 18, 0);
    put16(h + 16, tcp_sum(net_get_ip(), rip, h, 20));

    tx_busy = 1;
    net_ip_send(rip, 6, h, 20);
    tx_busy = 0;
}

/* ---------- прийом ---------- */

static tcb_t *tcp_find(uint32_t rip, uint16_t rport, uint16_t lport)
{
    for (int i = 0; i < TCP_MAX_CONN; i++)
        if (tcbs[i].used && tcbs[i].rip == rip && tcbs[i].rport == rport && tcbs[i].lport == lport)
            return &tcbs[i];
    return 0;
}

static void tcp_rx(uint32_t src, uint32_t dst, const uint8_t *p, uint32_t len)
{
    if (len < 20) return;
    if (tcp_sum(src, dst, p, len) != 0) return;             /* биту суму відкидаємо */

    uint16_t sport = get16(p), dport = get16(p + 2);
    uint32_t seq = get32(p + 4), ack = get32(p + 8);
    uint32_t doff = (uint32_t)(p[12] >> 4) * 4;
    uint8_t fl = p[13];
    if (doff < 20 || doff > len) return;

    const uint8_t *data = p + doff;
    uint32_t dlen = len - doff;

    tcb_t *c = tcp_find(src, sport, dport);
    if (!c) {
        if (!(fl & F_RST)) tcp_reply_rst(src, sport, dport, fl, seq, ack, dlen);
        return;
    }

    if (fl & F_RST) { c->reset = 1; return; }

    if (!c->established) {                                  /* чекаємо SYN-ACK */
        if ((fl & (F_SYN | F_ACK)) == (F_SYN | F_ACK) && ack == c->snd_nxt) {
            c->rcv_nxt = seq + 1;
            c->snd_una = ack;
            c->peer_mss = 536;
            for (uint32_t i = 20; i + 3 < doff; ) {         /* розібрати опції, шукаємо MSS */
                uint8_t kind = p[i];
                if (kind == 0) break;
                if (kind == 1) { i++; continue; }
                uint8_t olen = p[i + 1];
                if (olen < 2) break;
                if (kind == 2 && olen == 4) c->peer_mss = get16(p + i + 2);
                i += olen;
            }
            c->established = 1;
            tcp_ack(c);
        }
        return;
    }

    if ((fl & F_ACK) && seq_le(c->snd_una, ack) && seq_le(ack, c->snd_nxt))
        c->snd_una = ack;
    if (c->fin_sent && c->snd_una == c->snd_nxt) c->fin_acked = 1;

    int need_ack = 0;
    uint32_t seg_end = seq + dlen;                          /* де закінчуються дані цього сегмента */

    if (dlen > 0) {
        uint32_t off = 0;
        uint32_t s = seq;
        if (seq_lt(s, c->rcv_nxt)) { off = c->rcv_nxt - s; s = c->rcv_nxt; }   /* вже отримана частина */

        if (off >= dlen) {
            need_ack = 1;                                   /* чисте повторення — просто підтверджуємо */
        } else if (s == c->rcv_nxt) {
            uint32_t n = dlen - off;
            uint32_t room = rx_free(c);
            if (n > room) n = room;                         /* чесно тримаємо вікно */
            for (uint32_t i = 0; i < n; i++)
                c->rx[(c->rx_head + c->rx_count + i) & (TCP_RXBUF - 1)] = data[off + i];
            c->rx_count += n;
            c->rcv_nxt += n;
            need_ack = 1;
        } else {
            need_ack = 1;                                   /* прогалина: дублікат ACK, нехай повторять */
        }
    }

    if (fl & F_FIN) {
        if (seg_end == c->rcv_nxt && !c->fin_rcvd) { c->rcv_nxt++; c->fin_rcvd = 1; }
        need_ack = 1;
    }

    if (need_ack) tcp_ack(c);
}

void net_tcp_init(void) { net_register_proto(6, tcp_rx); }

/* ---------- API ---------- */

static tcb_t *get(int s)
{
    if (s < 0 || s >= TCP_MAX_CONN || !tcbs[s].used) return 0;
    return &tcbs[s];
}

int net_tcp_connect(uint32_t ip, uint16_t port, uint32_t timeout_ms)
{
    if (!net_ready()) return -1;

    int idx = -1;
    for (int i = 0; i < TCP_MAX_CONN; i++) if (!tcbs[i].used) { idx = i; break; }
    if (idx < 0) return -3;

    tcb_t *c = &tcbs[idx];
    uint8_t *rx = (uint8_t *)kmalloc(TCP_RXBUF);
    if (!rx) return -3;

    static uint16_t port_rot;
    static uint32_t iss_rot;

    uint8_t *z = (uint8_t *)c;
    for (uint32_t i = 0; i < sizeof *c; i++) z[i] = 0;

    uint16_t lport;
    for (;;) {                                              /* локальний порт, якого ще ніхто не тримає */
        lport = (uint16_t)(40000u + (port_rot++ % 20000u));
        int busy = 0;
        for (int i = 0; i < TCP_MAX_CONN; i++)
            if (tcbs[i].used && tcbs[i].lport == lport) busy = 1;
        if (!busy) break;
    }

    c->rx = rx;
    c->rip = ip;
    c->rport = port;
    c->lport = lport;
    c->snd_una = now_ms() * 1000u + (iss_rot += 64000u);
    c->snd_nxt = c->snd_una + 1;                            /* SYN займає один номер */
    c->used = 1;

    uint32_t t0 = now_ms();
    uint32_t rto = 1000;
    uint32_t last = 0;
    int sent = 0;

    while ((uint32_t)(now_ms() - t0) < timeout_ms) {
        uint32_t now = now_ms();
        if (!sent || (uint32_t)(now - last) >= rto) {
            if (sent) rto *= 2;
            tcp_xmit(c, F_SYN, 0, 0, c->snd_una);
            last = now;
            sent = 1;
        }
        netdev_poll_all();
        if (c->established) return idx;
        if (c->reset) { net_tcp_close(idx); return -2; }
        sched_yield();
    }

    c->reset = 1;
    net_tcp_close(idx);
    return -1;
}

int net_tcp_send(int s, const uint8_t *data, uint32_t len)
{
    tcb_t *c = get(s);
    if (!c || !c->established || c->fin_sent || c->reset) return -1;

    uint32_t mss = c->peer_mss ? c->peer_mss : 536;
    if (mss > TCP_MSS) mss = TCP_MSS;

    uint32_t sent = 0;
    while (sent < len) {
        uint32_t n = len - sent;
        if (n > mss) n = mss;

        uint32_t seq = c->snd_nxt;
        c->snd_nxt += n;

        uint32_t rto = 500;
        int tries = 0, acked = 0;
        while (!acked) {
            tcp_xmit(c, F_PSH | F_ACK, data + sent, n, seq);
            uint32_t t0 = now_ms();
            while ((uint32_t)(now_ms() - t0) < rto) {
                netdev_poll_all();
                if (c->reset) return -1;
                if (seq_le(seq + n, c->snd_una)) { acked = 1; break; }
                sched_yield();
            }
            if (!acked) {
                if (++tries >= 6) return -1;
                rto = rto < 4000 ? rto * 2 : rto;
            }
        }
        sent += n;
    }
    return (int)len;
}

/* >0 — байти; 0 — друга сторона закрила і даних більше немає; -1 — скинуто; -2 — таймаут */
int net_tcp_recv(int s, uint8_t *buf, uint32_t max, uint32_t timeout_ms)
{
    tcb_t *c = get(s);
    if (!c) return -1;

    uint32_t t0 = now_ms();
    for (;;) {
        if (c->rx_count > 0) {
            uint32_t n = c->rx_count < max ? c->rx_count : max;
            for (uint32_t i = 0; i < n; i++)
                buf[i] = c->rx[(c->rx_head + i) & (TCP_RXBUF - 1)];
            c->rx_head = (c->rx_head + n) & (TCP_RXBUF - 1);
            c->rx_count -= n;
            if (c->last_win < 4096u && rx_free(c) >= 4096u && !c->reset)
                tcp_ack(c);                                 /* оновлення вікна, щоб передача не зависла */
            return (int)n;
        }
        if (c->fin_rcvd) return 0;
        if (c->reset) return -1;
        if ((uint32_t)(now_ms() - t0) >= timeout_ms) return -2;
        netdev_poll_all();
        sched_yield();
    }
}

void net_tcp_close(int s)
{
    tcb_t *c = get(s);
    if (!c) return;

    if (c->established && !c->fin_sent && !c->reset) {
        uint32_t seq = c->snd_nxt;
        c->snd_nxt++;                                       /* FIN займає один номер */
        c->fin_sent = 1;

        uint32_t t0 = now_ms();
        uint32_t last = 0;
        int sent = 0;
        while (!c->fin_acked && !c->reset && (uint32_t)(now_ms() - t0) < 1500) {
            uint32_t now = now_ms();
            if (!sent || (uint32_t)(now - last) >= 500) {
                tcp_xmit(c, F_FIN | F_ACK, 0, 0, seq);
                last = now;
                sent = 1;
            }
            netdev_poll_all();
            sched_yield();
        }
    }

    if (c->rx) kfree(c->rx);
    c->rx = 0;
    c->used = 0;
    c->established = 0;
}