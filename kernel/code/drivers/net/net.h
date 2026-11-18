#ifndef MERDEN_NET_H
#define MERDEN_NET_H

#include <stdint.h>

/* IPv4-адреси зберігаються в host order: 10.0.2.15 = 0x0A00020F */
#define NET_IP(a, b, c, d) \
    (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | (uint32_t)(d))

/* Викликати один раз під час завантаження (після kheap_init і scheduler_init). */
void net_init(void);

int  net_ready(void);                         /* 1, якщо є мережева карта */
void net_set_config(uint32_t ip, uint32_t mask, uint32_t gw, uint32_t dns);
uint32_t net_get_ip(void);
uint32_t net_get_mask(void);
uint32_t net_get_gw(void);
uint32_t net_get_dns(void);
const uint8_t *net_get_mac(void);
int  net_link_up(void);

/* Відправка IPv4-пакета. 0 — відправлено, <0 — немає ARP-відповіді / помилка. */
int  net_ip_send(uint32_t dst, uint8_t proto, const uint8_t *payload, uint32_t len);

/* Обробник вхідних пакетів протоколу (для майбутніх UDP=17 і TCP=6). */
typedef void (*net_proto_fn)(uint32_t src_ip, uint32_t dst_ip, const uint8_t *payload, uint32_t len);
void net_register_proto(uint8_t proto, net_proto_fn fn);

/* ping: надсилає count ICMP echo; out — виведення рядка (напр. у шелл). Повертає кількість відповідей. */
int  net_ping(uint32_t ip, int count, void (*out)(const char *line));

/* ---- UDP ---- */
typedef void (*net_udp_fn)(uint32_t src_ip, uint16_t src_port, const uint8_t *data, uint32_t len);
void net_udp_init(void);                                    /* реєструє UDP в IP-шарі (викликає net_init) */
int  net_udp_bind(uint16_t port, net_udp_fn fn);            /* 0 — ок, <0 — таблиця повна */
void net_udp_unbind(uint16_t port);
int  net_udp_send(uint32_t dst_ip, uint16_t src_port, uint16_t dst_port, const uint8_t *data, uint32_t len);

/* ---- TCP (клієнт) ---- */
void net_tcp_init(void);                                    /* реєструє TCP в IP-шарі (викликає net_init) */
/* повертає номер сокета >=0; -1 таймаут; -2 відмова (RST); -3 немає ресурсів */
int  net_tcp_connect(uint32_t ip, uint16_t port, uint32_t timeout_ms);
int  net_tcp_send(int sock, const uint8_t *data, uint32_t len);   /* len — успіх, <0 — помилка */
/* >0 байти; 0 — друга сторона закрила і даних більше немає; -1 скинуто; -2 таймаут */
int  net_tcp_recv(int sock, uint8_t *buf, uint32_t max, uint32_t timeout_ms);
void net_tcp_close(int sock);

/* ---- HTTP (його кличе браузер) ---- */
int  net_http_get(const char *url, char *buf, int cap);

/* ---- DHCP / DNS ---- */
int  net_dhcp(void);                                        /* 0 — адресу отримано, <0 — ні (старі налаштування лишаються) */
int  net_parse_ip(const char *s, uint32_t *ip);             /* "a.b.c.d" (весь рядок) -> host order; 1 — ок */
/* 0 — ок; -1 — таймаут/немає DNS; -2 — такого імені немає; -3 — некоректне ім'я. Приймає і "a.b.c.d". */
int  net_dns_resolve(const char *name, uint32_t *ip_out);

/* Допоміжне форматування */
char *net_fmt_ip(char *dst, uint32_t ip);     /* повертає вказівник на кінець рядка */
char *net_fmt_u32(char *dst, uint32_t v);
char *net_fmt_mac(char *dst, const uint8_t *mac);

/* Команди шелла: ifconfig, ping. Повертає 1, якщо команду оброблено. */
int  net_shell_command(const char *cmd);

#endif