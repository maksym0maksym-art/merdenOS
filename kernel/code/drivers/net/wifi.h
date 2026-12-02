#ifndef MERDEN_WIFI_H
#define MERDEN_WIFI_H
#include <stdint.h>

/* Wi-Fi core: driver interface + scan/connect state + WPA2-PSK key derivation.
 * A chip driver (iwlwifi, ath9k, rtl8xxx, ...) fills a wifi_driver_t and calls wifi_register().
 * Until a driver registers, the network manager in the panel shows the detected hardware id. */

#define WIFI_MAX_AP 24
#define WIFI_SEC_OPEN 0
#define WIFI_SEC_WEP  1   /* not supported */
#define WIFI_SEC_PSK  2   /* WPA / WPA2-PSK */
#define WIFI_SEC_SAE  3   /* WPA3: not supported */

#define WIFI_IDLE        0
#define WIFI_CONNECTING  1
#define WIFI_CONNECTED   2

typedef struct {
    char    ssid[33];
    uint8_t bssid[6];
    int8_t  rssi;        /* dBm */
    uint8_t channel;
    uint8_t sec;
} wifi_ap_t;

typedef struct wifi_driver {
    const char *name;
    int carries_traffic;  /* 1: the driver also registered a net_device, DHCP runs after connect */
    int (*scan)(struct wifi_driver *d, wifi_ap_t *out, int max);               /* count or <0 */
    int (*connect)(struct wifi_driver *d, const wifi_ap_t *ap, const uint8_t *pmk); /* pmk == 0 for open networks; 0 = ok */
    void (*disconnect)(struct wifi_driver *d);
    int (*status)(struct wifi_driver *d, int8_t *rssi);                         /* WIFI_IDLE/CONNECTING/CONNECTED */
    void *priv;
} wifi_driver_t;

int         wifi_init(void);                    /* boot: PCI probe, "wifi=demo" in the GRUB cmdline enables the virtual demo adapter */
int         wifi_register(wifi_driver_t *d);    /* 0 = ok */
int         wifi_present(void);                 /* a driver is registered */
const char *wifi_adapter_name(void);
int         wifi_hw_known(void);                /* Wi-Fi hardware seen on PCI (driver or not) */
const char *wifi_hw_id(void);                   /* "8086:2723" */
const char *wifi_hw_line(int i);                /* detail lines about the detected Intel card (i = 0, 1) */
int         iwl_probe(int deep);                /* Intel bring-up, see iwl.c */
const char *iwl_line(int i);
int         wifi_scan(void);                    /* number of networks or <0 */
int         wifi_ap_count(void);
const wifi_ap_t *wifi_ap(int i);
/* 0 ok, -1 failed, -2 bad passphrase length (8..63), -3 security not supported, -4 no adapter */
int         wifi_connect(int idx, const char *passphrase);
void        wifi_disconnect(void);
int         wifi_state(void);
const char *wifi_current_ssid(void);
int         wifi_rssi(void);

/* WPA2-PSK: PMK = PBKDF2-HMAC-SHA1(passphrase, ssid, 4096, 32) */
int  wifi_psk_from_passphrase(const char *pass, const char *ssid, uint8_t out[32]);
void sha1(const uint8_t *data, uint32_t len, uint8_t out[20]);
void hmac_sha1(const uint8_t *key, uint32_t klen, const uint8_t *data, uint32_t len, uint8_t out[20]);
void pbkdf2_sha1(const uint8_t *pass, uint32_t plen, const uint8_t *salt, uint32_t slen,
                 uint32_t iters, uint8_t *out, uint32_t outlen);
#endif
