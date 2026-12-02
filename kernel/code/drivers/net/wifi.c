/* Wi-Fi core: driver registry, scan list, connect/disconnect, PCI hardware probe, optional virtual demo adapter. */
#include <stdint.h>
#include "wifi.h"
#include "net.h"
#include "../../../headers/PCI.h"
#include "../../../headers/bootmod.h"

static wifi_driver_t *drv;
static wifi_ap_t aps[WIFI_MAX_AP];
static int n_aps;
static int cur_idx = -1;
static wifi_ap_t cur_ap;
static char hw_id[16];
static int hw_seen;

static void hex4(char *d, uint32_t v) {
    static const char H[] = "0123456789abcdef";
    d[0] = H[(v >> 12) & 15]; d[1] = H[(v >> 8) & 15]; d[2] = H[(v >> 4) & 15]; d[3] = H[v & 15];
}

int wifi_register(wifi_driver_t *d) {
    if (!d || !d->scan || !d->connect || drv) return -1;
    drv = d;
    return 0;
}
int wifi_present(void) { return drv != 0; }
const char *wifi_adapter_name(void) { return drv ? drv->name : "none"; }
int wifi_hw_known(void) { return hw_seen; }
const char *wifi_hw_id(void) { return hw_id; }
const char *wifi_hw_line(int i) { return iwl_line(i); }

int wifi_scan(void) {
    if (!drv) return -4;
    int n = drv->scan(drv, aps, WIFI_MAX_AP);
    n_aps = n < 0 ? 0 : n;
    cur_idx = -1;
    return n;
}
int wifi_ap_count(void) { return n_aps; }
const wifi_ap_t *wifi_ap(int i) { return (i >= 0 && i < n_aps) ? &aps[i] : 0; }

int wifi_connect(int idx, const char *pass) {
    if (!drv) return -4;
    if (idx < 0 || idx >= n_aps) return -1;
    const wifi_ap_t *ap = &aps[idx];
    uint8_t pmk[32];
    const uint8_t *k = 0;
    if (ap->sec == WIFI_SEC_WEP || ap->sec == WIFI_SEC_SAE) return -3;
    if (ap->sec == WIFI_SEC_PSK) {
        if (!pass || wifi_psk_from_passphrase(pass, ap->ssid, pmk) != 0) return -2;
        k = pmk;
    }
    int r = drv->connect(drv, ap, k);
    for (int i = 0; i < 32; i++) pmk[i] = 0;
    if (r != 0) return -1;
    cur_ap = *ap; cur_idx = idx;
    if (drv->carries_traffic) net_dhcp();
    return 0;
}
void wifi_disconnect(void) { if (drv && drv->disconnect) drv->disconnect(drv); cur_idx = -1; }

int wifi_state(void) {
    if (!drv || !drv->status) return WIFI_IDLE;
    int8_t r = 0;
    return drv->status(drv, &r);
}
int wifi_rssi(void) {
    if (!drv || !drv->status) return -100;
    int8_t r = -100;
    drv->status(drv, &r);
    return r;
}
const char *wifi_current_ssid(void) { return cur_idx >= 0 ? cur_ap.ssid : ""; }

/* ---------- virtual demo adapter: wifi=demo in the GRUB cmdline (UI testing, carries no traffic) ---------- */
static int demo_state;
static int8_t demo_rssi = -52;
static int demo_tick;

static void put_ap(wifi_ap_t *a, const char *s, int8_t rssi, uint8_t ch, uint8_t sec, uint8_t b5) {
    int i = 0;
    while (s[i] && i < 32) { a->ssid[i] = s[i]; i++; }
    a->ssid[i] = 0;
    for (int k = 0; k < 5; k++) a->bssid[k] = (uint8_t)(0x02 + k);
    a->bssid[5] = b5; a->rssi = rssi; a->channel = ch; a->sec = sec;
}
static int demo_scan(wifi_driver_t *d, wifi_ap_t *out, int max) {
    (void)d;
    demo_tick++;
    int8_t j = (int8_t)((demo_tick * 3) % 7);
    if (max < 5) return -1;
    put_ap(&out[0], "Home-5G",       (int8_t)(-45 - j), 36, WIFI_SEC_PSK,  1);
    put_ap(&out[1], "Cafe Guest",    (int8_t)(-61 - j), 6,  WIFI_SEC_OPEN, 2);
    put_ap(&out[2], "Neighbor",      (int8_t)(-72 - j), 11, WIFI_SEC_PSK,  3);
    put_ap(&out[3], "Office-WPA3",   (int8_t)(-68 - j), 1,  WIFI_SEC_SAE,  4);
    put_ap(&out[4], "Old-Router",    (int8_t)(-80 + j), 9,  WIFI_SEC_WEP,  5);
    return 5;
}
static int demo_connect(wifi_driver_t *d, const wifi_ap_t *ap, const uint8_t *pmk) {
    (void)d; (void)pmk;
    demo_rssi = ap->rssi; demo_state = WIFI_CONNECTED;
    return 0;
}
static void demo_disconnect(wifi_driver_t *d) { (void)d; demo_state = WIFI_IDLE; }
static int demo_status(wifi_driver_t *d, int8_t *rssi) { (void)d; if (rssi) *rssi = demo_rssi; return demo_state; }
static wifi_driver_t demo_drv = { "Demo Wi-Fi (virtual, no traffic)", 0, demo_scan, demo_connect, demo_disconnect, demo_status, 0 };

static int has_word(const char *c, const char *w) {
    if (!c) return 0;
    while (*c) {
        while (*c == ' ') c++;
        const char *p = c, *q = w;
        while (*p && *p != ' ' && *q && *p == *q) { p++; q++; }
        if (!*q && (!*p || *p == ' ')) return 1;
        while (*c && *c != ' ') c++;
    }
    return 0;
}

int wifi_init(void) {
    for (int i = 0; i < 8; i++) {
        pci_device_t d;
        if (!pci_find_class_n(0x02, 0x80, 0x00, i, &d)) break;     /* "other network controller" = Wi-Fi cards */
        hex4(hw_id, d.vendor_id); hw_id[4] = ':'; hex4(hw_id + 5, d.device_id); hw_id[9] = 0;
        hw_seen = 1;
        break;
    }
    if (hw_seen) iwl_probe(has_word(bootmod_cmdline(), "wifi=probe"));
    if (has_word(bootmod_cmdline(), "wifi=demo")) wifi_register(&demo_drv);
    return drv != 0;
}
