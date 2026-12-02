/* settings.c - the "Settings" app: colour themes, terminal transparency, screen resolution, internet.
 *
 * Three pages: Themes, Display, Network.
 *
 * Keys:
 *   mouse    click a tab / theme / mode / button; drag the slider (transparency is applied on release)
 *   Tab      next page
 *   Up/Down  choose a theme, a mode or a Wi-Fi network,  Enter - apply / connect
 *   Left/Right  transparency -/+ 5 % (Themes)
 *   S / R / U   (Network) scan Wi-Fi / renew DHCP / scan USB for a tethering phone
 *   Esc      close (in the password field: cancel)
 *
 * The window is painted with the colours of the active theme, so it changes together with it.
 */
#include <stdint.h>
#include "gui.h"
#include "theme.h"
#include "../../kernel/code/drivers/net/net.h"
#include "../../kernel/code/drivers/net/wifi.h"
#include "../../kernel/headers/usb_net.h"
#include "../../kernel/headers/usbfs.h"

#define PAD         20
#define MAX_CARD_W  640
#define ROW_GAP     6
#define SL_H        8          /* slider track thickness */
#define TAB_H       (GUI_CHAR_H + 14)
#define TAB_GAP     8
#define LH          (GUI_CHAR_H + 6)     /* line height on the Network page */
#define N_MAX_HITS  16
#define NH_RENEW    1
#define NH_USBSCAN  2
#define NH_WIFISCAN 3
#define NH_AP       10

enum { TAB_THEMES = 0, TAB_DISPLAY, TAB_NETWORK, TAB_COUNT };
static const char *const tab_names[TAB_COUNT] = { "Themes", "Display", "Network" };

typedef struct { int x, y, w, h, id; } nhit_t;

typedef struct {
    int used;
    gui_window_t *win;
    int tab;                   /* active tab */
    int dsel;                  /* highlighted mode on the Display tab */
    int sel;                   /* row highlighted by the keyboard */
    int dragging;              /* dragging the slider */
    int pending;               /* % while dragging (applied on release) */
    int cw, ch;                /* last known client size */
    /* layout (client-area coordinates) */
    int card_w, row_h, y0, sl_y, tw;
    /* Network page */
    int nsel;                  /* highlighted Wi-Fi network */
    int npass_mode, npass_len; /* typing a password */
    char npass[64];
    char nmsg[64];
    int nhit_n;
    nhit_t nhit[N_MAX_HITS];
} settings_t;

static settings_t S;

static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }

/* t/256: 0 -> a, 256 -> b */
static uint32_t mixc(uint32_t a, uint32_t b, int t)
{
    uint32_t out = 0;
    for (int sh = 16; sh >= 0; sh -= 8) {
        int ca = (int)((a >> sh) & 255), cb = (int)((b >> sh) & 255);
        out |= (uint32_t)(ca + (cb - ca) * t / 256) << sh;
    }
    return out;
}

static void layout(void)
{
    int n = theme_count();
    S.card_w = S.cw - 2 * PAD;
    if (S.card_w > MAX_CARD_W) S.card_w = MAX_CARD_W;
    if (S.card_w < 200) S.card_w = 200;
    S.tw = S.card_w;

    S.y0 = PAD + TAB_H + 12;
    /* bottom: label + track + hint */
    int bottom = 14 + GUI_CHAR_H + 10 + SL_H + 18 + GUI_CHAR_H + PAD;
    int avail = S.ch - S.y0 - bottom;
    int rh = avail / n - ROW_GAP;
    if (rh > 56) rh = 56;
    if (rh < 32) rh = 32;
    S.row_h = rh;
    S.sl_y = S.y0 + n * (rh + ROW_GAP) + 14 + GUI_CHAR_H + 10;
}

static int tab_w(int i) { return slen(tab_names[i]) * GUI_CHAR_W + 28; }
static int tab_x(int i)
{
    int x = PAD;
    for (int k = 0; k < i; k++) x += tab_w(k) + TAB_GAP;
    return x;
}
/* tab under the point (x,y) in client coordinates, or -1 */
static int tab_hit(int x, int y)
{
    if (y < PAD - 4 || y >= PAD + TAB_H + 4) return -1;
    for (int i = 0; i < TAB_COUNT; i++)
        if (x >= tab_x(i) && x < tab_x(i) + tab_w(i)) return i;
    return -1;
}

static int pct_from_x(int x)
{
    int p = ((x - PAD) * THEME_ALPHA_MAX + S.tw / 2) / S.tw;
    if (p < 0) p = 0;
    if (p > THEME_ALPHA_MAX) p = THEME_ALPHA_MAX;
    return p;
}

static int on_slider(int x, int y)
{
    return x >= PAD - 10 && x <= PAD + S.tw + 10 && y >= S.sl_y - 14 && y <= S.sl_y + SL_H + 14;
}

static void num_to_str(int v, char *out)       /* "15%" */
{
    char tmp[8]; int n = 0, p = 0;
    if (v <= 0) tmp[n++] = '0';
    while (v > 0 && n < 6) { tmp[n++] = (char)('0' + v % 10); v /= 10; }
    while (n > 0) out[p++] = tmp[--n];
    out[p++] = '%'; out[p] = 0;
}

/* "1920x1080" */
static int res_str(char *out, int w, int h)
{
    char tmp[8]; int n, p = 0;
    n = 0; if (w <= 0) tmp[n++] = '0'; while (w > 0 && n < 7) { tmp[n++] = (char)('0' + w % 10); w /= 10; }
    while (n > 0) out[p++] = tmp[--n];
    out[p++] = 'x';
    n = 0; if (h <= 0) tmp[n++] = '0'; while (h > 0 && n < 7) { tmp[n++] = (char)('0' + h % 10); h /= 10; }
    while (n > 0) out[p++] = tmp[--n];
    out[p] = 0;
    return p;
}

/* geometry of the rows on the Display tab */
static int disp_row_h(int n)
{
    int bottom = GUI_CHAR_H * 2 + 30 + PAD;
    int rh = (S.ch - S.y0 - bottom) / (n ? n : 1) - ROW_GAP;
    if (rh > 44) rh = 44;
    if (rh < 24) rh = 24;
    return rh;
}

static int disp_cur_index(void)
{
    int cw_, ch_, w, h, n = gui_resolution_count();
    gui_get_resolution(&cw_, &ch_);
    for (int i = 0; i < n; i++) {
        gui_resolution_get(i, &w, &h);
        if (w == cw_ && h == ch_) return i;
    }
    return 0;
}

static void paint_display(int cx, int cy, int cw, int ch)
{
    (void)cw; (void)ch;
    const theme_t *t = g_theme;
    uint32_t bg = t->panel, fg = t->text, dim = t->dim, acc = t->accent;
    uint32_t card   = mixc(bg, fg, 20);
    uint32_t card_a = mixc(bg, acc, 56);

    int n = gui_resolution_count();
    int curw, curh;
    gui_get_resolution(&curw, &curh);
    char buf[24];

    if (n == 0) {
        gui_draw_text(cx + PAD, cy + S.y0, "Resolution switching is not available.", fg);
        gui_draw_text(cx + PAD, cy + S.y0 + GUI_CHAR_H + 8,
                      "Needs the BGA driver: VirtualBox VBoxVGA or QEMU std VGA,", dim);
        gui_draw_text(cx + PAD, cy + S.y0 + 2 * (GUI_CHAR_H + 8),
                      "and at least 16 MB of video memory.", dim);
    } else {
        int rh = disp_row_h(n);
        if (S.dsel < 0 || S.dsel >= n) S.dsel = 0;
        for (int i = 0; i < n; i++) {
            int w, h;
            gui_resolution_get(i, &w, &h);
            int active = (w == curw && h == curh);
            int x = cx + PAD, y = cy + S.y0 + i * (rh + ROW_GAP);
            int w2 = S.card_w;

            if (active)            gui_draw_rrect(x - 2, y - 2, w2 + 4, rh + 4, acc);
            else if (i == S.dsel)  gui_draw_rrect(x - 2, y - 2, w2 + 4, rh + 4, mixc(bg, fg, 90));
            gui_draw_rrect(x, y, w2, rh, active ? card_a : card);

            res_str(buf, w, h);
            gui_draw_text(x + 14, y + (rh - GUI_CHAR_H) / 2, buf, fg);
            if (active) {
                const char *a = "Active";
                gui_draw_text(x + w2 - 12 - slen(a) * GUI_CHAR_W, y + (rh - GUI_CHAR_H) / 2, a, acc);
            }
        }
    }

    int by = cy + S.ch - PAD - GUI_CHAR_H * 2 - 6;
    char cur[40]; int p = 0;
    const char *lbl = "Current: ";
    while (lbl[p]) { cur[p] = lbl[p]; p++; }
    res_str(cur + p, curw, curh);
    gui_draw_text(cx + PAD, by, cur, fg);
    if (S.cw >= 480)
        gui_draw_text(cx + PAD, by + GUI_CHAR_H + 6, "Up/Down, Enter: apply   Tab: switch page", dim);
}

/* ================= Network page ================= */

static int ncat(char *d, int cap, int n, const char *s) { while (*s && n < cap - 1) d[n++] = *s++; d[n] = 0; return n; }

static void nmsg_set(const char *s) { ncat(S.nmsg, (int)sizeof S.nmsg, 0, s); }

static void nhit_add(int x, int y, int w, int h, int id)
{
    if (S.nhit_n < N_MAX_HITS) { nhit_t *q = &S.nhit[S.nhit_n++]; q->x = x; q->y = y; q->w = w; q->h = h; q->id = id; }
}

/* button; rx/ry are client-area coordinates */
static void nbtn(int cx, int cy, int rx, int ry, int w, int h, const char *label, int id)
{
    const theme_t *t = g_theme;
    gui_draw_rrect(cx + rx, cy + ry, w, h, t->accent);
    gui_draw_text(cx + rx + (w - slen(label) * GUI_CHAR_W) / 2, cy + ry + (h - GUI_CHAR_H) / 2, label, t->on_accent);
    nhit_add(rx, ry, w, h, id);
}

/* "Label:  value" line */
static void nline(int cx, int cy, int rx, int ry, const char *label, const char *val, uint32_t vcol)
{
    const theme_t *t = g_theme;
    gui_draw_text(cx + rx, cy + ry, label, t->dim);
    gui_draw_text(cx + rx + 12 * GUI_CHAR_W, cy + ry, val, vcol);
}

static int wifi_signal_level(int rssi) { return rssi > -55 ? 4 : rssi > -65 ? 3 : rssi > -75 ? 2 : 1; }

static void paint_network(int cx, int cy, int cw, int ch)
{
    (void)cw;
    const theme_t *t = g_theme;
    uint32_t bg = t->panel, fg = t->text, dim = t->dim, acc = t->accent;
    uint32_t card = mixc(bg, fg, 20), card_a = mixc(bg, acc, 56);
    int w = S.card_w, rx = PAD, ry = S.y0;
    char b[96], ip[24];
    int n;
    S.nhit_n = 0;

    /* ---- connection ---- */
    int ready = net_ready(), up = ready && net_link_up();
    int h1 = 14 + LH * 7 + 4;
    gui_draw_rrect(cx + rx, cy + ry, w, h1, card);
    gui_draw_text(cx + rx + 14, cy + ry + 10, "Connection", fg);
    {
        const char *st = up ? "Connected" : "Offline";
        gui_draw_text(cx + rx + w - 14 - slen(st) * GUI_CHAR_W, cy + ry + 10, st, up ? acc : 0xE63946);
    }
    int ly = ry + 10 + LH, lx = rx + 14;
    if (usb_net_present()) { n = ncat(b, 96, 0, "USB tethering ("); n = ncat(b, 96, n, usb_net_name()); ncat(b, 96, n, ")"); }
    else ncat(b, 96, 0, ready ? "Ethernet" : "none");
    nline(cx, cy, lx, ly, "Type", b, fg);                                   ly += LH;
    if (up) net_fmt_ip(ip, net_get_ip()); else ncat(ip, 24, 0, "-");
    nline(cx, cy, lx, ly, "IP address", ip, fg);                             ly += LH;
    if (up) { net_fmt_ip(ip, net_get_gw()); n = ncat(b, 96, 0, ip); n = ncat(b, 96, n, "   mask "); net_fmt_ip(ip, net_get_mask()); ncat(b, 96, n, ip); }
    else ncat(b, 96, 0, "-");
    nline(cx, cy, lx, ly, "Gateway", b, fg);                                 ly += LH;
    if (up) net_fmt_ip(ip, net_get_dns()); else ncat(ip, 24, 0, "-");
    nline(cx, cy, lx, ly, "DNS", ip, fg);                                    ly += LH;
    if (ready) net_fmt_mac(b, net_get_mac()); else ncat(b, 96, 0, "-");
    nline(cx, cy, lx, ly, "MAC", b, fg);                                     ly += LH;
    nbtn(cx, cy, lx, ly - 2, 16 * GUI_CHAR_W, GUI_CHAR_H + 8, "Renew DHCP", NH_RENEW);
    ry += h1 + 8;

    /* ---- USB tethering ---- */
    int h2 = 14 + LH * 2 + GUI_CHAR_H + 18;
    gui_draw_rrect(cx + rx, cy + ry, w, h2, card);
    gui_draw_text(cx + rx + 14, cy + ry + 10, "USB tethering (phone)", fg);
    {
        int maxc = (w - 28) / GUI_CHAR_W;
        n = ncat(b, 96, 0, usb_net_status());
        if (n > maxc) { b[maxc] = 0; }
        gui_draw_text(cx + rx + 14, cy + ry + 10 + LH, b, usb_net_present() ? acc : dim);
    }
    nbtn(cx, cy, rx + 14, ry + 10 + LH * 2, 16 * GUI_CHAR_W, GUI_CHAR_H + 8, "Scan USB", NH_USBSCAN);
    ry += h2 + 8;

    /* ---- Wi-Fi ---- */
    int h3 = S.ch - ry - PAD - (S.cw >= 480 ? GUI_CHAR_H + 6 : 0);
    if (h3 < 80) h3 = 80;
    gui_draw_rrect(cx + rx, cy + ry, w, h3, card);
    gui_draw_text(cx + rx + 14, cy + ry + 10, "Wi-Fi", fg);
    ly = ry + 10 + LH;
    if (wifi_present()) {
        n = ncat(b, 96, 0, wifi_adapter_name());
        if (wifi_state() == WIFI_CONNECTED) { n = ncat(b, 96, n, "  -  connected to "); ncat(b, 96, n, wifi_current_ssid()); }
        gui_draw_text(cx + rx + 14, cy + ly, b, wifi_state() == WIFI_CONNECTED ? acc : dim);
        ly += LH;
        nbtn(cx, cy, rx + 14, ly - 2, 16 * GUI_CHAR_W, GUI_CHAR_H + 8, "Scan Wi-Fi", NH_WIFISCAN);
        ly += GUI_CHAR_H + 14;
        int cnt = wifi_ap_count();
        int reserve = (S.npass_mode ? 2 : 1) * LH + 6;
        for (int i = 0; i < cnt && i < N_MAX_HITS - NH_AP + 10 && ly + GUI_CHAR_H + 10 <= ry + h3 - reserve; i++) {
            const wifi_ap_t *ap = wifi_ap(i);
            int rh = GUI_CHAR_H + 8;
            int on = (i == S.nsel);
            gui_draw_rrect(cx + rx + 10, cy + ly, w - 20, rh, on ? card_a : mixc(card, fg, 14));
            int lvl = wifi_signal_level(ap->rssi);
            for (int k = 0; k < 4; k++) gui_draw_rect(cx + rx + 20 + k * 5, cy + ly + rh - 6 - (3 + k * 3), 3, 3 + k * 3, k < lvl ? fg : dim);
            n = ncat(b, 96, 0, ap->ssid);
            gui_draw_text(cx + rx + 50, cy + ly + 4, b, fg);
            const char *sec = ap->sec == WIFI_SEC_OPEN ? "open" : ap->sec == WIFI_SEC_PSK ? "secured" : "unsupported";
            gui_draw_text(cx + rx + w - 20 - slen(sec) * GUI_CHAR_W, cy + ly + 4, sec, dim);
            nhit_add(rx + 10, ly, w - 20, rh, NH_AP + i);
            ly += rh + 4;
        }
        if (S.npass_mode) {
            const wifi_ap_t *ap = wifi_ap(S.nsel);
            n = ncat(b, 96, 0, "Password for "); ncat(b, 96, n, ap ? ap->ssid : "");
            gui_draw_text(cx + rx + 14, cy + ly, b, fg);
            ly += LH;
            for (int i = 0; i < S.npass_len && i < 40; i++) b[i] = '*';
            n = S.npass_len < 40 ? S.npass_len : 40;
            b[n] = '_'; b[n + 1] = 0;
            gui_draw_text(cx + rx + 14, cy + ly, b, fg);
        }
    } else if (wifi_hw_known()) {
        n = ncat(b, 96, 0, "No driver for this card yet. PCI id "); ncat(b, 96, n, wifi_hw_id());
        gui_draw_text(cx + rx + 14, cy + ly, b, dim);
        for (int k = 0; k < 2; k++) {
            const char *dl = wifi_hw_line(k);
            if (!dl[0]) continue;
            ly += LH;
            int maxc = (w - 28) / GUI_CHAR_W;
            n = ncat(b, 96, 0, dl);
            if (n > maxc) b[maxc] = 0;
            gui_draw_text(cx + rx + 14, cy + ly, b, dim);
        }
    } else {
        gui_draw_text(cx + rx + 14, cy + ly, "No Wi-Fi adapter found.", dim);
    }
    if (S.nmsg[0]) gui_draw_text(cx + rx + 14, cy + ry + h3 - LH, S.nmsg, 0xE6A23C);
    if (S.cw >= 480)
        gui_draw_text(cx + PAD, cy + S.ch - PAD - GUI_CHAR_H, "S: Wi-Fi scan   R: renew DHCP   U: scan USB   Tab: next page", dim);
    (void)ch; (void)bg;
}

static void net_wifi_scan(void)
{
    int n = wifi_scan();
    S.nsel = 0; S.npass_mode = 0;
    nmsg_set(n < 0 ? "Wi-Fi scan failed" : n == 0 ? "No networks found" : "Scan finished");
}

static void net_wifi_connect(void)
{
    int r = wifi_connect(S.nsel, S.npass_len ? S.npass : 0);
    nmsg_set(r == 0 ? "Connected" : r == -2 ? "Passphrase must be 8-63 characters" : r == -3 ? "This security type is not supported" : "Connection failed");
    if (r != -2) S.npass_mode = 0;
    for (int i = 0; i < 64; i++) S.npass[i] = 0;
    S.npass_len = 0;
}

static void net_wifi_activate(void)
{
    const wifi_ap_t *ap = wifi_ap(S.nsel);
    S.nmsg[0] = 0;
    if (!ap) return;
    if (ap->sec == WIFI_SEC_PSK) { S.npass_mode = 1; S.npass_len = 0; S.npass[0] = 0; }
    else net_wifi_connect();
}

static void net_renew(void)
{
    nmsg_set(net_ready() ? (net_dhcp() == 0 ? "DHCP lease renewed" : "DHCP failed, keeping the old address") : "No network adapter");
}

static void net_usb_scan(void)
{
    usbfs_rescan();
    nmsg_set(usb_net_present() ? "USB network adapter found" : "No USB tethering adapter (turn on USB tethering on the phone)");
}

static void paint(gui_window_t *w, int cx, int cy, int cw, int ch, void *ctx)
{
    (void)w; (void)ctx;
    S.cw = cw; S.ch = ch;
    layout();

    const theme_t *t = g_theme;
    uint32_t bg = t->panel, fg = t->text, dim = t->dim, acc = t->accent;
    uint32_t card   = mixc(bg, fg, 20);
    uint32_t card_a = mixc(bg, acc, 56);

    gui_draw_rect(cx, cy, cw, ch, bg);

    for (int i = 0; i < TAB_COUNT; i++) {
        int on = (i == S.tab);
        int tx0 = cx + tab_x(i), ty0 = cy + PAD;
        gui_draw_rrect(tx0, ty0, tab_w(i), TAB_H, on ? acc : card);
        gui_draw_text(tx0 + 14, ty0 + (TAB_H - GUI_CHAR_H) / 2, tab_names[i], on ? t->on_accent : fg);
    }

    if (S.tab == TAB_DISPLAY) { paint_display(cx, cy, cw, ch); return; }
    if (S.tab == TAB_NETWORK) { paint_network(cx, cy, cw, ch); return; }

    int n = theme_count();
    for (int i = 0; i < n; i++) {
        const theme_t *th = theme_get(i);
        int active = (i == theme_index());
        int x = cx + PAD, y = cy + S.y0 + i * (S.row_h + ROW_GAP);
        int h = S.row_h, w2 = S.card_w;

        if (active)           gui_draw_rrect(x - 2, y - 2, w2 + 4, h + 4, acc);
        else if (i == S.sel)  gui_draw_rrect(x - 2, y - 2, w2 + 4, h + 4, mixc(bg, fg, 90));
        gui_draw_rrect(x, y, w2, h, active ? card_a : card);

        /* thumbnail: a "terminal window" in the colours of the theme + an accent dot */
        int pw = 76, ph = h - 14;
        if (ph < 20) ph = 20;
        int px = x + 10, py = y + (h - ph) / 2;
        gui_draw_rect(px, py, pw, ph, th->accent);
        gui_draw_rect(px + 2, py + 2, pw - 4, ph - 4, th->term_bg);
        int ly = py + ph / 2 - 6;
        gui_draw_rect(px + 7,  ly,     8,  3, th->term_prompt);
        gui_draw_rect(px + 19, ly,     30, 3, th->term_fg);
        gui_draw_rect(px + 7,  ly + 7, 22, 3, th->term_dir);
        gui_draw_rect(px + pw - 12, py + 6, 5, 5, th->accent);

        gui_draw_text(px + pw + 14, y + (h - GUI_CHAR_H) / 2, th->name, fg);
        if (active) {
            const char *a = "Active";
            gui_draw_text(x + w2 - 12 - slen(a) * GUI_CHAR_W, y + (h - GUI_CHAR_H) / 2, a, acc);
        }
    }

    /* transparency */
    int pct = S.dragging ? S.pending : theme_alpha_pct();
    int ly = cy + S.sl_y - GUI_CHAR_H - 10;
    gui_draw_text(cx + PAD, ly, "Transparency", fg);
    char val[8]; num_to_str(pct, val);
    gui_draw_text(cx + PAD + S.tw - slen(val) * GUI_CHAR_W, ly, val, acc);

    int tx = cx + PAD, ty = cy + S.sl_y;
    gui_draw_rrect(tx, ty, S.tw, SL_H, mixc(bg, fg, 60));
    int fillw = pct * S.tw / THEME_ALPHA_MAX;
    if (fillw >= SL_H) gui_draw_rrect(tx, ty, fillw, SL_H, acc);
    gui_draw_rrect(tx + fillw - 7, ty - 9, 14, SL_H + 18, fg);

    if (cw >= 560)
        gui_draw_text(cx + PAD, ty + SL_H + 18,
                      "Up/Down, Enter: theme   Left/Right: transparency", dim);
}

static void on_key(gui_window_t *w, const gui_key_t *k, void *ctx)
{
    (void)ctx;
    int n = theme_count();
    if (k->code == GUI_KEY_TAB && !S.npass_mode) {
        S.tab = (S.tab + 1) % TAB_COUNT;
        if (S.tab == TAB_DISPLAY) S.dsel = disp_cur_index();
        gui_window_invalidate_client(w);
        return;
    }
    if (S.tab == TAB_NETWORK) {
        int c = k->code;
        if (S.npass_mode) {
            if (c == GUI_KEY_ESC) { S.npass_mode = 0; S.npass_len = 0; S.npass[0] = 0; S.nmsg[0] = 0; }
            else if (c == GUI_KEY_ENTER) net_wifi_connect();
            else if (c == GUI_KEY_BACKSPACE) { if (S.npass_len > 0) S.npass[--S.npass_len] = 0; }
            else if (c >= 32 && c < 127 && S.npass_len < 63) { S.npass[S.npass_len++] = (char)c; S.npass[S.npass_len] = 0; }
            gui_window_invalidate_client(w);
            return;
        }
        int cnt = wifi_ap_count();
        switch (c) {
        case GUI_KEY_UP:    if (S.nsel > 0) S.nsel--; break;
        case GUI_KEY_DOWN:  if (S.nsel + 1 < cnt) S.nsel++; break;
        case GUI_KEY_ENTER: net_wifi_activate(); break;
        case GUI_KEY_ESC:   gui_window_request_close(w); return;
        case 's': case 'S': if (wifi_present()) net_wifi_scan(); break;
        case 'r': case 'R': net_renew(); break;
        case 'u': case 'U': net_usb_scan(); break;
        default: return;
        }
        gui_window_invalidate_client(w);
        return;
    }
    if (S.tab == TAB_DISPLAY) {
        int dn = gui_resolution_count();
        switch (k->code) {
        case GUI_KEY_UP:    if (dn) S.dsel = (S.dsel + dn - 1) % dn; break;
        case GUI_KEY_DOWN:  if (dn) S.dsel = (S.dsel + 1) % dn;      break;
        case GUI_KEY_ENTER: {
            int rw, rh;
            if (gui_resolution_get(S.dsel, &rw, &rh)) gui_request_resolution(rw, rh);
            return;
        }
        case GUI_KEY_ESC:   gui_window_request_close(w); return;
        default: return;
        }
        gui_window_invalidate_client(w);
        return;
    }
    switch (k->code) {
    case GUI_KEY_UP:    S.sel = (S.sel + n - 1) % n; break;
    case GUI_KEY_DOWN:  S.sel = (S.sel + 1) % n;     break;
    case GUI_KEY_ENTER: theme_set(S.sel);            break;
    case GUI_KEY_LEFT:  theme_set_alpha_pct(theme_alpha_pct() - 5); break;
    case GUI_KEY_RIGHT: theme_set_alpha_pct(theme_alpha_pct() + 5); break;
    case GUI_KEY_ESC:   gui_window_request_close(w); return;
    default: return;
    }
    gui_window_invalidate_client(w);
}

static void on_click(gui_window_t *w, int x, int y, void *ctx)
{
    (void)ctx;
    layout();

    int th = tab_hit(x, y);
    if (th >= 0) {
        if (th != S.tab) {
            S.tab = th;
            if (S.tab == TAB_DISPLAY) S.dsel = disp_cur_index();
            gui_window_invalidate_client(w);
        }
        return;
    }

    if (S.tab == TAB_NETWORK) {
        for (int i = 0; i < S.nhit_n; i++) {
            nhit_t *q = &S.nhit[i];
            if (x < q->x || x >= q->x + q->w || y < q->y || y >= q->y + q->h) continue;
            if (q->id == NH_RENEW) net_renew();
            else if (q->id == NH_USBSCAN) net_usb_scan();
            else if (q->id == NH_WIFISCAN) net_wifi_scan();
            else if (q->id >= NH_AP) { S.nsel = q->id - NH_AP; net_wifi_activate(); }
            gui_window_invalidate_client(w);
            return;
        }
        return;
    }

    if (S.tab == TAB_DISPLAY) {
        int dn = gui_resolution_count();
        int rh = disp_row_h(dn);
        for (int i = 0; i < dn; i++) {
            int ry = S.y0 + i * (rh + ROW_GAP);
            if (x >= PAD && x < PAD + S.card_w && y >= ry && y < ry + rh) {
                int rw, rhh;
                S.dsel = i;
                if (gui_resolution_get(i, &rw, &rhh)) gui_request_resolution(rw, rhh);
                gui_window_invalidate_client(w);
                return;
            }
        }
        return;
    }

    if (on_slider(x, y)) {
        S.dragging = 1;
        S.pending = pct_from_x(x);
        theme_set_alpha_pct(S.pending);          /* a click without dragging applies at once */
        gui_window_invalidate_client(w);
        return;
    }

    int n = theme_count();
    for (int i = 0; i < n; i++) {
        int ry = S.y0 + i * (S.row_h + ROW_GAP);
        if (x >= PAD && x < PAD + S.card_w && y >= ry && y < ry + S.row_h) {
            S.sel = i;
            theme_set(i);
            gui_window_invalidate_client(w);
            return;
        }
    }
}

/* while dragging we only repaint the slider; the terminals are updated on release (otherwise it lags) */
static void on_drag(gui_window_t *w, int x, int y, void *ctx)
{
    (void)y; (void)ctx;
    if (!S.dragging) return;
    int p = pct_from_x(x);
    if (p != S.pending) {
        S.pending = p;
        gui_window_invalidate_client(w);
    }
}

static void on_release(gui_window_t *w, int x, int y, void *ctx)
{
    (void)x; (void)y; (void)ctx;
    if (!S.dragging) return;
    S.dragging = 0;
    theme_set_alpha_pct(S.pending);
    gui_window_invalidate_client(w);
}

static void on_close(gui_window_t *w, void *ctx)
{
    (void)w; (void)ctx;
    S.used = 0;
    S.win = 0;
    S.dragging = 0;
    S.npass_mode = 0;
    for (int i = 0; i < 64; i++) S.npass[i] = 0;
    S.npass_len = 0;
}

static const gui_ops_t settings_ops = {
    .paint   = paint,
    .key     = on_key,
    .click   = on_click,
    .drag    = on_drag,
    .release = on_release,
    .close   = on_close,
    .opaque  = 1,
};

gui_window_t *gui_settings_open(void)
{
    if (S.used) {
        gui_window_focus(S.win);
        return S.win;
    }

    gui_window_t *win = gui_window_create(160, 50, 640, 700, "Settings");
    if (!win) return 0;

    gui_window_set_icon(win, GUI_ICON_APP);      /* gui.c picks the gear by the title "Settings" */

    S.used = 1;
    S.win = win;
    S.sel = theme_index();
    S.tab = TAB_THEMES;
    S.dsel = 0;
    S.dragging = 0;
    S.pending = theme_alpha_pct();
    S.nsel = 0; S.npass_mode = 0; S.npass_len = 0; S.nmsg[0] = 0; S.nhit_n = 0;
    S.cw = 600; S.ch = 660;

    gui_window_set_ops(win, &settings_ops, &S);
    gui_window_focus(win);
    return win;
}
