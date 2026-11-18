/*
 * Команди шелла для мережі:
 *   ifconfig                        показати налаштування
 *   setip <ip> <gw> [mask]          задати адресу вручну (DNS = шлюз)
 *   dhcp                            отримати адресу автоматично
 *   nslookup <ім'я>                 дізнатись IP за іменем
 *   ping <ip|ім'я> [кількість]
 * Підключення: у shell_execute_command() додати
 *     else if (net_shell_command(command)) { return; }
 */

#include <stdint.h>
#include "net.h"

void shell_print(char *text);

static void out_line(const char *line)
{
    shell_print((char *)line);
    shell_print("\n");
}

static int starts_with(const char *s, const char *prefix)
{
    while (*prefix) { if (*s++ != *prefix++) return 0; }
    return 1;
}

static int is_word(const char *s, const char *w)        /* s == w, кінцеві пробіли дозволені */
{
    while (*w) { if (*s++ != *w++) return 0; }
    while (*s == ' ') s++;
    return *s == 0;
}

static const char *skip_spaces(const char *s) { while (*s == ' ') s++; return s; }

/* a.b.c.d на початку рядка (для setip); *end — одразу за адресою */
static int parse_ip_prefix(const char *s, uint32_t *out, const char **end)
{
    char tmp[16];
    int n = 0;
    while ((*s >= '0' && *s <= '9') || *s == '.') {
        if (n >= 15) return 0;
        tmp[n++] = *s++;
    }
    tmp[n] = 0;
    if (!net_parse_ip(tmp, out)) return 0;
    *end = s;
    return 1;
}

static char *put_str(char *d, const char *s)
{
    while (*s) *d++ = *s++;
    *d = 0;
    return d;
}

static void cmd_ifconfig(void)
{
    char line[96];
    char *d;

    if (!net_ready()) { out_line("net: no network card (e1000 not found)"); return; }

    d = put_str(line, "eth0   MAC ");
    d = net_fmt_mac(d, net_get_mac());
    d = put_str(d, "   link ");
    d = put_str(d, net_link_up() ? "up" : "down");
    out_line(line);

    d = put_str(line, "       IP ");
    d = net_fmt_ip(d, net_get_ip());
    d = put_str(d, "   mask ");
    d = net_fmt_ip(d, net_get_mask());
    out_line(line);

    d = put_str(line, "       gateway ");
    d = net_fmt_ip(d, net_get_gw());
    d = put_str(d, "   dns ");
    d = net_fmt_ip(d, net_get_dns());
    out_line(line);
}

/* Повертає 1 і заповнює ip, якщо ім'я/адресу вдалось визначити; інакше друкує причину. */
static int resolve_or_report(const char *host, uint32_t *ip, const char *who)
{
    int rc = net_dns_resolve(host, ip);
    if (rc == 0) return 1;

    char line[96];
    char *d = put_str(line, who);
    d = put_str(d, ": ");
    if (rc == -3)      d = put_str(d, "bad host name");
    else if (rc == -2) { d = put_str(d, "host not found: "); d = put_str(d, host); }
    else               d = put_str(d, "DNS timeout (check dns in ifconfig, or use `dhcp`)");
    out_line(line);
    return 0;
}

/* Бере перше слово з p у host; *after — за ним */
static int take_word(const char *p, char *host, int max, const char **after)
{
    int n = 0;
    while (*p && *p != ' ') {
        if (n >= max - 1) return 0;
        host[n++] = *p++;
    }
    host[n] = 0;
    *after = p;
    return n > 0;
}

int net_shell_command(const char *cmd)
{
    if (is_word(cmd, "ifconfig") || is_word(cmd, "ipconfig") || is_word(cmd, "net")) {
        cmd_ifconfig();
        return 1;
    }

    if (is_word(cmd, "dhcp")) {
        out_line("DHCP: asking for an address...");
        if (net_dhcp() == 0) cmd_ifconfig();
        else out_line("DHCP: no answer, settings unchanged (use `setip`)");
        return 1;
    }

    if (is_word(cmd, "setip")) {
        out_line("usage: setip <ip> <gateway> [mask]   (dns = gateway)");
        return 1;
    }

    if (starts_with(cmd, "setip ")) {
        uint32_t ip, gw, mask = NET_IP(255, 255, 255, 0);
        const char *end;
        const char *p = skip_spaces(cmd + 6);
        if (!parse_ip_prefix(p, &ip, &end)) { out_line("setip: bad ip"); return 1; }
        p = skip_spaces(end);
        if (!parse_ip_prefix(p, &gw, &end)) { out_line("setip: bad gateway"); return 1; }
        p = skip_spaces(end);
        if (*p && !parse_ip_prefix(p, &mask, &end)) { out_line("setip: bad mask"); return 1; }
        net_set_config(ip, mask, gw, gw);
        cmd_ifconfig();
        return 1;
    }

    if (is_word(cmd, "nslookup")) {
        out_line("usage: nslookup <host>");
        return 1;
    }

    if (starts_with(cmd, "nslookup ")) {
        char host[64];
        const char *after;
        if (!take_word(skip_spaces(cmd + 9), host, sizeof host, &after)) { out_line("nslookup: bad host name"); return 1; }

        uint32_t ip;
        if (resolve_or_report(host, &ip, "nslookup")) {
            char line[96];
            char *d = put_str(line, host);
            d = put_str(d, " -> ");
            net_fmt_ip(d, ip);
            out_line(line);
        }
        return 1;
    }

    if (is_word(cmd, "ping")) {
        out_line("usage: ping <ip|host> [count]");
        return 1;
    }

    if (starts_with(cmd, "ping ")) {
        char host[64];
        const char *p;
        if (!take_word(skip_spaces(cmd + 5), host, sizeof host, &p)) { out_line("ping: bad host name"); return 1; }

        uint32_t ip;
        if (!resolve_or_report(host, &ip, "ping")) return 1;

        uint32_t dummy;
        if (!net_parse_ip(host, &dummy)) {                 /* було ім'я — показати, що знайшли */
            char line[96];
            char *d = put_str(line, host);
            d = put_str(d, " is ");
            net_fmt_ip(d, ip);
            out_line(line);
        }

        int count = 4;
        p = skip_spaces(p);
        if (*p >= '0' && *p <= '9') {
            count = 0;
            while (*p >= '0' && *p <= '9') { count = count * 10 + (*p - '0'); p++; if (count > 100) break; }
            if (count < 1) count = 1;
            if (count > 100) count = 100;
        }

        net_ping(ip, count, out_line);
        return 1;
    }

    return 0;
}