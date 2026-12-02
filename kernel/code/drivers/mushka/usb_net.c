/* USB tethering adapter on top of the xHCI driver: RNDIS and CDC-ECM.
 * Receive is polled from the net task (netdev_poll_all, every ~2 ms) with a non-blocking bulk IN transfer. */
#include <stdint.h>
#include "../../../headers/xhci.h"
#include "../../../headers/usb_dbg.h"
#include "../../../headers/usb_net.h"
#include "../../../headers/usb_net_proto.h"
#include "../net/netdev.h"

void net_use_device(struct net_device *d, int is_usb);   /* NET.c */
void net_release_device(struct net_device *d);

#define RX_CHUNK 1024u
#define ACC_MAX  4096u

static uint8_t cfg_buf[512]       __attribute__((aligned(64)));
static uint8_t ctl_buf[1100]      __attribute__((aligned(4096)));
static uint8_t tx_buf[2048]       __attribute__((aligned(4096)));
static uint8_t rx_buf[RX_CHUNK]   __attribute__((aligned(4096)));
static uint8_t acc_buf[ACC_MAX];

typedef struct {
    xhci_dev_t *dev;
    int kind, up, slot, rx_armed;
    uint16_t vid, pid, out_mps;
    uint8_t ctrl_if, mac[6];
    uint32_t req, acc_len, rx_frames, tx_frames, errors;
} usbnet_t;

static usbnet_t un;
static struct net_device un_dev;
static int un_dev_registered;
static char status_buf[96];

static int un_alive(void) {
    return un.up && un.dev && un.dev->used && un.dev->vid == un.vid && un.dev->pid == un.pid && un.dev->slot == un.slot;
}

/* ---------- RNDIS control channel ---------- */
static int rndis_cmd(const uint8_t *msg, uint32_t mlen, uint32_t cmplt, uint32_t id, uint32_t *status, uint32_t *rlen) {
    un_copy(ctl_buf, msg, mlen);
    int r = xhci_control(un.dev, 0x21, 0x00, 0, un.ctrl_if, ctl_buf, (uint16_t)mlen);     /* SEND_ENCAPSULATED_COMMAND */
    if (r < 0) return -1;
    for (int t = 0; t < 100; t++) {
        r = xhci_control(un.dev, 0xA1, 0x01, 0, un.ctrl_if, ctl_buf, 1024);               /* GET_ENCAPSULATED_RESPONSE */
        if (r >= 16 && rndis_is_cmplt(ctl_buf, (uint32_t)r, cmplt, id, status)) { *rlen = (uint32_t)r; return 0; }
        usb_delay_ms(10);
    }
    return -2;
}

static int rndis_attach(void) {
    uint8_t m[40]; uint32_t st = 0, rl = 0, id, n;
    id = ++un.req; n = rndis_make_init(m, id);
    if (rndis_cmd(m, n, RNDIS_INITIALIZE_CMPLT, id, &st, &rl) || st != 0) { usb_printf("[usbnet] RNDIS initialize failed (status %x)\n", st); return -1; }
    id = ++un.req; n = rndis_make_query(m, id, OID_802_3_PERMANENT_ADDRESS);
    if (rndis_cmd(m, n, RNDIS_QUERY_CMPLT, id, &st, &rl) || st != 0) { usb_printf("[usbnet] RNDIS MAC query failed (status %x)\n", st); return -1; }
    const uint8_t *dp; uint32_t dl;
    if (!rndis_query_data(ctl_buf, rl, &dp, &dl) || dl < 6) { usb_printf("[usbnet] RNDIS MAC reply is malformed\n"); return -1; }
    un_copy(un.mac, dp, 6);
    id = ++un.req; n = rndis_make_set(m, id, OID_GEN_CURRENT_PACKET_FILTER, 0x0D);            /* directed | broadcast | all multicast */
    if (rndis_cmd(m, n, RNDIS_SET_CMPLT, id, &st, &rl) || st != 0) { usb_printf("[usbnet] RNDIS packet filter failed (status %x)\n", st); return -1; }
    return 0;
}

/* ---------- netdev glue ---------- */
static int un_tx(struct net_device *nd, const uint8_t *data, uint32_t len) {
    (void)nd;
    if (!un_alive()) return NETDEV_ERR;
    if (len < 14 || len > 1514) return NETDEV_ERR_INVALID;
    uint32_t total;
    if (un.kind == UN_KIND_RNDIS) total = rndis_wrap(tx_buf, data, len);
    else { un_copy(tx_buf, data, len); total = len; }
    if (un.out_mps && (total % un.out_mps) == 0) {              /* a transfer that is a multiple of the packet size needs a terminator: pad one byte */
        tx_buf[total++] = 0;
        if (un.kind == UN_KIND_RNDIS) un_put32(tx_buf + 4, total);
    }
    uint32_t act = 0;
    int r = xhci_bulk(un.dev, 0, tx_buf, total, &act, 500);
    if (r != 0) { un.errors++; if (r == XHCI_E_NODEV) un.up = 0; return NETDEV_ERR; }
    un.tx_frames++;
    return NETDEV_OK;
}

static void un_deliver(void) {                                  /* a complete USB transfer is in acc_buf */
    if (un.kind == UN_KIND_ECM) {
        if (un.acc_len >= 14) { un.rx_frames++; netdev_receive(&un_dev, acc_buf, un.acc_len); }
        return;
    }
    uint32_t off = 0;
    for (int guard = 0; guard < 16 && off < un.acc_len; guard++) {
        uint32_t used = 0, fl = 0; const uint8_t *f = 0;
        int r = rndis_next(acc_buf, un.acc_len, off, &used, &f, &fl);
        if (r == 1) { un.rx_frames++; netdev_receive(&un_dev, f, fl); }
        else if (r != 2) break;                                 /* incomplete or garbage: drop the rest */
        off += used;
    }
}

static void un_poll(struct net_device *nd) {
    (void)nd;
    if (!un_alive()) return;
    for (int guard = 0; guard < 8; guard++) {
        if (!un.rx_armed) {
            int r = xhci_intr_submit(un.dev, rx_buf, RX_CHUNK);     /* queues a normal TRB on the bulk IN ring */
            if (r != 0) { un.errors++; if (r == XHCI_E_NODEV) un.up = 0; return; }
            un.rx_armed = 1;
        }
        uint32_t act = 0;
        int r = xhci_intr_poll(un.dev, &act);
        if (r == 0) return;                                         /* nothing yet */
        un.rx_armed = 0;
        if (r < 0) { un.errors++; un.acc_len = 0; if (r == XHCI_E_NODEV) un.up = 0; else xhci_intr_recover(un.dev); return; }
        if (un.acc_len + act > ACC_MAX) un.acc_len = 0;             /* overflow: resync */
        un_copy(acc_buf + un.acc_len, rx_buf, act);
        un.acc_len += act;
        if (act < RX_CHUNK) {                                       /* short packet: the transfer is complete */
            un_deliver();
            un.acc_len = 0;
        }
    }
}

/* ---------- attach ---------- */
int usb_net_probe(xhci_dev_t *d, void *arg) {
    (void)arg;
    if (d->dclass == 9) return 0;                                   /* hub */
    int r = xhci_control(d, 0x80, 6, 0x0200, 0, cfg_buf, 9);
    if (r < 9) return 0;
    uint32_t total = (uint32_t)cfg_buf[2] | ((uint32_t)cfg_buf[3] << 8);
    if (total < 9) return 0;
    if (total > sizeof cfg_buf) total = sizeof cfg_buf;
    r = xhci_control(d, 0x80, 6, 0x0200, 0, cfg_buf, (uint16_t)total);
    if (r < 9) return 0;
    if ((uint32_t)r < total) total = (uint32_t)r;

    un_cfg_t c;
    int kind = un_parse_config(cfg_buf, total, &c);
    if (kind == UN_KIND_NCM) { usb_printf("[usbnet] %04x:%04x offers CDC-NCM tethering: not supported yet (choose RNDIS on the phone)\n", d->vid, d->pid); return 0; }
    if (kind == UN_KIND_NONE) return 0;

    usb_printf("[usbnet] %s adapter %04x:%04x (bulk IN %02x/%u, OUT %02x/%u)\n", kind == UN_KIND_RNDIS ? "RNDIS" : "CDC-ECM",
               d->vid, d->pid, c.in_ep, c.in_mps, c.out_ep, c.out_mps);
    r = xhci_configure_bulk(d, c.cfg_value, c.in_ep, c.in_mps, c.in_burst, c.out_ep, c.out_mps, c.out_burst);
    if (r) { usb_printf("[usbnet] cannot configure the endpoints (%d)\n", r); return 0; }

    un.dev = d; un.kind = kind; un.slot = d->slot; un.vid = d->vid; un.pid = d->pid;
    un.ctrl_if = c.ctrl_if; un.out_mps = c.out_mps; un.acc_len = 0; un.rx_armed = 0; un.up = 0;

    if (kind == UN_KIND_RNDIS) {
        if (rndis_attach()) { un.dev = 0; return 0; }
    } else {
        if (c.data_alt) xhci_control(d, 0x01, 0x0B, c.data_alt, c.data_if, 0, 0);          /* SET_INTERFACE: the alternate setting with endpoints */
        int ok = 0;
        if (c.imac) {
            int n = xhci_control(d, 0x80, 6, (uint16_t)(0x0300 | c.imac), 0x0409, ctl_buf, 64);
            ok = n > 0 && un_parse_mac_string(ctl_buf, (uint32_t)n, un.mac);
        }
        if (!ok) { un.mac[0] = 0x02; un.mac[1] = 0x4D; un.mac[2] = 0x44; un.mac[3] = 0x00; un.mac[4] = (uint8_t)(d->pid >> 8); un.mac[5] = (uint8_t)d->pid; }
        xhci_control(d, 0x21, 0x43, 0x000E, un.ctrl_if, 0, 0);                              /* SET_ETHERNET_PACKET_FILTER */
    }
    un.up = 1;

    if (!un_dev_registered) {
        un_dev.name[0] = 'u'; un_dev.name[1] = 'e'; un_dev.name[2] = 't'; un_dev.name[3] = 'h'; un_dev.name[4] = '0'; un_dev.name[5] = 0;
        un_dev.mtu = 1500; un_dev.transmit = un_tx; un_dev.poll = un_poll; un_dev.driver_data = &un;
        for (int i = 0; i < 6; i++) un_dev.mac[i] = un.mac[i];
        if (netdev_register(&un_dev) != NETDEV_OK) { usb_printf("[usbnet] netdev table is full\n"); un.up = 0; return 0; }
        un_dev_registered = 1;
    } else {
        for (int i = 0; i < 6; i++) un_dev.mac[i] = un.mac[i];
    }
    net_use_device(&un_dev, 1);
    return 1;
}

void usb_net_forget_all(void) {
    if (un_dev_registered) net_release_device(&un_dev);
    un.up = 0; un.dev = 0; un.rx_armed = 0; un.acc_len = 0;
}

/* ---------- status for the UI ---------- */
int         usb_net_present(void)  { return un_alive(); }
int         usb_net_link_up(void)  { return un_alive(); }
const char *usb_net_name(void)     { return un_alive() ? (un.kind == UN_KIND_RNDIS ? "RNDIS" : "CDC-ECM") : ""; }
uint16_t    usb_net_vid(void)      { return un.vid; }
uint16_t    usb_net_pid(void)      { return un.pid; }
uint32_t    usb_net_rx_frames(void){ return un.rx_frames; }
uint32_t    usb_net_tx_frames(void){ return un.tx_frames; }
uint32_t    usb_net_errors(void)   { return un.errors; }

static int sc(int n, const char *s) { while (*s && n < 95) status_buf[n++] = *s++; status_buf[n] = 0; return n; }
static int sd(int n, uint32_t v) { char t[11]; int k = 0; if (!v) t[k++] = '0'; while (v) { t[k++] = (char)('0' + v % 10); v /= 10; } while (k && n < 95) status_buf[n++] = t[--k]; status_buf[n] = 0; return n; }

const char *usb_net_status(void) {
    if (!un_alive()) { sc(0, "No USB network adapter. Plug the phone in, turn on USB tethering, then Scan."); return status_buf; }
    int n = sc(0, usb_net_name());
    n = sc(n, " adapter active, rx "); n = sd(n, un.rx_frames);
    n = sc(n, " / tx "); n = sd(n, un.tx_frames);
    n = sc(n, " frames, errors "); sd(n, un.errors);
    return status_buf;
}
