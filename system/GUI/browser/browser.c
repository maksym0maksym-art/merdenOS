
#include <stdint.h>
#include "../gui.h"
#include "browser.h"
#include "web.h"
#include "../../../kernel/headers/memory.h"
#include "../../../kernel/headers/usbfs.h"
#include "../../../kernel/headers/ram_files.h"
#include "../../../kernel/headers/png.h"
#include "../../../kernel/headers/klog.h"
#include "../../../kernel/headers/schluder.h"

#define gui_draw_text(x, y, s, c)  gui_draw_text_font((x), (y), (s), (c), FONT_DEFAULT)
#define gui_draw_char(x, y, ch, c) gui_draw_char_font((x), (y), (ch), (c), FONT_DEFAULT)

#define BR_COUNT   3
#define HIST_MAX   16
#define TB_H       34
#define ST_H       22
#define CON_LINES  24
#define CON_W      170
#define CON_H      (CON_LINES * 18 + 8)
#define LOAD_MAX   (768u * 1024u)

#define C_TB     0x3A3A3D
#define C_BTN    0x4C4C50
#define C_BTN_D  0x38383B
#define C_BTN_HI 0x66666B
#define C_BTN_LO 0x2A2A2C
#define C_URL    0x242426
#define C_TXT    0xEDEDEF
#define C_DIM    0xA4A4AA
#define C_OFF    0x77777C
#define C_ACC    0xC9CED6
#define C_ST     0x2E2E30
#define C_SEP    0x1E1E20
#define C_ERR    0xFF9A9A
#define C_CON    0x1F1F21
#define C_CON_OK 0xCFE6CF

typedef struct {
    int           used;
    gui_window_t *win;
    wpage        *pg;
    webhost_t     host;
    char          url[768];
    char          urlbuf[768];
    int           url_len, url_cur, url_focus;
    int           scroll;
    int           cw, ch;
    char          hist[HIST_MAX][768];
    int           hn, hi;
    char          status[120];
    int           status_err;
    char          wtitle[128];
    char          con[CON_LINES][CON_W];
    uint8_t       con_err[CON_LINES];
    int           con_n;
    int           con_open;
    char          alert[160];
    int           alert_on;
    uint32_t      blink_phase;
    int           loading;
    int           home;
    char          home_q[128];
    int           home_len, home_cur;
} br_t;

static br_t brs[BR_COUNT];

void *web_raw_alloc(uint32_t n) { return kmalloc(n); }
void web_raw_free(void *p) { kfree(p); }

__attribute__((weak)) int net_http_get(const char *url, char *buf, int cap) {
    (void)url; (void)buf; (void)cap;
    return -1;
}

static void s_copy(char *dst, int sz, const char *src) { w_scopy(dst, sz, src); }
static void s_cat(char *dst, int sz, const char *src) { w_scat(dst, sz, src); }
static int  s_len(const char *s) { return w_len(s); }

static int has_prefix(const char *s, const char *p) { return w_nieq(s, p, w_len(p)); }

static int ends_with_ci(const char *s, const char *ext) {
    int l = s_len(s), e = s_len(ext);
    return l >= e && w_ieq(s + l - e, ext);
}

static void add_escaped(char *dst, int cap, const char *src, int n) {
    int o = s_len(dst);
    for (int i = 0; i < n && o < cap - 6; i++) {
        char c = src[i];
        if (c == '<') { s_copy(dst + o, cap - o, "&lt;"); o += 4; }
        else if (c == '>') { s_copy(dst + o, cap - o, "&gt;"); o += 4; }
        else if (c == '&') { s_copy(dst + o, cap - o, "&amp;"); o += 5; }
        else dst[o++] = c;
        dst[o] = 0;
    }
}

static int read_file(const char *path, char *buf, int cap, char *err, int errsz) {
    const char *p = path;
    if (has_prefix(p, "file://")) p += 7;
    int is_drive = 0;
    {
        int k = 0;
        if (p[0] == 'u' && p[1] == 's' && p[2] == 'b') k = 3;
        else if (p[0] == 'h' && p[1] == 'd') k = 2;
        if (k) { while (p[k] >= '0' && p[k] <= '9') k++; is_drive = p[k] == ':'; }
    }
    if (!is_drive) {
        FS_FILE *f = fs_find(p);
        if (f) {
            int n = (int)f->size; if (n > 1024) n = 1024; if (n > cap) n = cap;
            for (int i = 0; i < n; i++) buf[i] = f->data[i];
            return n;
        }
    }
    uint32_t got = 0;
    int rc = usbfs_read(p, buf, (uint32_t)cap, &got);
    if (rc == 0 || rc == -6) return (int)got;
    s_copy(err, errsz, is_drive ? usbfs_strerror(rc) : "file not found (RAM disk / USB: use usb0:/path)");
    return -1;
}

static int load_resource(const char *url0, char *buf, int cap, char *err, int errsz) {
    char url[768];
    s_copy(url, sizeof url, url0);
    for (int i = 0; url[i]; i++) if (url[i] == '#') { url[i] = 0; break; }
    for (int i = 0; url[i]; i++) if (url[i] == '?' && !has_prefix(url, "http")) { url[i] = 0; break; }

    if (has_prefix(url, "about:")) {
        const char *pg = browser_builtin_page(url + 6);
        if (!pg) { s_copy(err, errsz, "unknown about: page"); return -1; }
        int n = s_len(pg);
        if (n >= cap) n = cap - 1;
        for (int i = 0; i < n; i++) buf[i] = pg[i];
        buf[n] = 0;
        return n;
    }
    if (has_prefix(url, "http://") || has_prefix(url, "https://")) {
        int n = net_http_get(url, buf, cap - 1);
        if (n < 0) { s_copy(err, errsz, "network is not available yet (no NIC driver / TCP/IP / TLS)"); return -1; }
        buf[n] = 0;
        return n;
    }
    char *tmp = (char *)kmalloc((uint32_t)cap);
    if (!tmp) { s_copy(err, errsz, "out of memory"); return -1; }
    int n = read_file(url, tmp, cap - 1, err, errsz);
    if (n < 0) { kfree(tmp); return -1; }
    tmp[n] = 0;
    int out;
    if (ends_with_ci(url, ".png")) {
        buf[0] = 0;
        s_copy(buf, cap, "<html><body style='background:#2b2b2d;margin:0'><img src='");
        s_cat(buf, cap, url0);
        s_cat(buf, cap, "'></body></html>");
        out = s_len(buf);
    } else if (ends_with_ci(url, ".html") || ends_with_ci(url, ".htm") || ends_with_ci(url, ".xhtml")) {
        for (int i = 0; i < n; i++) buf[i] = tmp[i];
        buf[n] = 0;
        out = n;
    } else {
        buf[0] = 0;
        s_copy(buf, cap, "<html><head><meta charset='windows-1251'></head><body style='background:#ececee;color:#2b2b2e'><pre>");
        add_escaped(buf, cap, tmp, n);
        s_cat(buf, cap, "</pre></body></html>");
        out = s_len(buf);
    }
    kfree(tmp);
    return out;
}

static volatile uint32_t g_res_deadline;     /* після цього моменту підресурси (CSS/JS/картинки) не вантажимо */
static char g_res_name[96];                  /* що вантажиться зараз — для рядка статусу */
static void res_note(const char *url) {
    int l = 0; while (url[l]) l++;
    int s = l > 90 ? l - 90 : 0, k = 0;
    while (url[s] && k < 95) g_res_name[k++] = url[s++];
    g_res_name[k] = 0;
}
static int res_expired(void) { return g_res_deadline && (int32_t)(klog_uptime_ms() - g_res_deadline) > 0; }

static int host_fetch(void *u, const char *url, char *buf, int cap) {
    (void)u;
    char err[64];
    if (has_prefix(url, "about:")) return -1;
    if (has_prefix(url, "http://") || has_prefix(url, "https://")) {
        if (res_expired()) return -1;
        res_note(url);
        int r = net_http_get(url, buf, cap);
        g_res_name[0] = 0;
        return r;
    }
    return read_file(url, buf, cap, err, sizeof err);
}

static void host_log(void *u, int level, const char *msg);

/* diagnostics: one console line (Ctrl+K) per image: result, size and what the server really sent */
static void img_diag(void *u, const char *url, const char *what, int n, const uint8_t *buf) {
    char m[160]; int o = 0;
    const char *p;
    for (p = "img "; *p && o < 150; p++) m[o++] = *p;
    for (p = what; *p && o < 150; p++) m[o++] = *p;
    if (o < 150) m[o++] = ' ';
    { char t[12]; int k = 0, v = n < 0 ? -n : n; if (n < 0 && o < 150) m[o++] = '-';
      if (v == 0) t[k++] = '0'; while (v && k < 11) { t[k++] = (char)('0' + v % 10); v /= 10; }
      while (k && o < 150) m[o++] = t[--k]; }
    if (o < 150) m[o++] = ' ';
    if (buf && n > 0 && buf[0] == '<') {            /* html error page: show its text, tags stripped */
        int in = 0, c = 0;
        for (int i = 0; i < n && i < 400 && o < 150 && c < 60; i++) {
            if (buf[i] == '<') in = 1; else if (buf[i] == '>') { in = 0; if (c && m[o - 1] != ' ') m[o++] = ' '; }
            else if (!in && buf[i] >= 32) { m[o++] = (char)buf[i]; c++; }
        }
        if (o < 150) m[o++] = ' ';
    }
    /* short reason for the alt text of the empty image frame */
    {
        char *e = web_img_err; int k = 0; e[0] = 0;
        if (what[0] == 'S') { const char *t = "skipped: not png/svg"; while (*t && k < 90) e[k++] = *t++; }
        else if (what[0] == 'l' || n <= 0) { const char *t = "no data from server"; while (*t && k < 90) e[k++] = *t++; }
        else if (buf && buf[0] == '<') {
            int in = 0, c = 0;
            for (int i = 0; i < n && i < 600 && k < 90 && c < 80; i++) {
                if (buf[i] == '<') in = 1;
                else if (buf[i] == '>') { in = 0; if (c && e[k - 1] != ' ') e[k++] = ' '; }
                else if (!in && buf[i] >= 32) { e[k++] = (char)buf[i]; c++; }
            }
        } else if (what[0] == 'p' && what[4] == 'F') { const char *t = "bad PNG data"; while (*t && k < 90) e[k++] = *t++; }
        else if (what[0] == 's' && what[4] == 'F') { const char *t = "bad SVG data"; while (*t && k < 90) e[k++] = *t++; }
        e[k] = 0;
    }
    int ul = 0; while (url[ul]) ul++;
    for (int i = ul > 70 ? ul - 70 : 0; url[i] && o < 158; i++) m[o++] = url[i];
    m[o] = 0;
    host_log(u, 0, m);
}

static uint32_t *host_image(void *u, const char *url, int *w, int *h) {
    int remote = has_prefix(url, "http://") || has_prefix(url, "https://");
    int is_svg = ends_with_ci(url, ".svg") || (remote && w_find(url, ".svg") >= 0);
    if (!is_svg && !ends_with_ci(url, ".png") && !(remote && w_find(url, ".png") >= 0)) { img_diag(u, url, "SKIP not png/svg", 0, 0); return 0; }
    if (remote && res_expired()) return 0;
    uint32_t cap = remote ? 512u * 1024u : 4u * 1024u * 1024u;
    uint8_t *buf = (uint8_t *)kmalloc(cap);
    if (!buf) return 0;
    char err[64];
    if (remote) res_note(url);
    int n = remote ? net_http_get(url, (char *)buf, (int)cap) : read_file(url, (char *)buf, (int)cap, err, sizeof err);
    g_res_name[0] = 0;
    uint32_t *px = 0;
    if (n > 0 && is_svg) {
        int sw = *w, sh = *h;     /* requested size from width/height attributes, 0 = intrinsic */
        px = svg_render((const char *)buf, n, &sw, &sh);
        if (px) { *w = sw; *h = sh; img_diag(u, url, "svg OK", n, 0); }
        else img_diag(u, url, "svg FAIL bytes", n, buf);
    } else if (n > 0) {
        uint32_t pw = 0, ph = 0; int e = 0;
        px = png_load(buf, (uint32_t)n, &pw, &ph, &e);
        if (px) { *w = (int)pw; *h = (int)ph; img_diag(u, url, "png OK", n, 0); }
        else img_diag(u, url, "png FAIL bytes", n, buf);
    } else img_diag(u, url, "load FAIL ret", n, 0);
    kfree(buf);
    return px;
}

static uint32_t host_now(void *u) { (void)u; return klog_uptime_ms(); }

static br_t *br_of_host(void *u) { return (br_t *)u; }

static void host_log(void *u, int level, const char *msg) {
    br_t *b = br_of_host(u);
    if (b->con_n > 0) {      /* collapse identical consecutive lines (scripts often fail in loops) */
        const char *last = b->con[b->con_n - 1]; const char *m = msg; int same = 1;
        for (int i = 0; i < CON_W - 1; i++) { if (last[i] != m[i]) { same = 0; break; } if (!m[i]) break; }
        if (same) return;
    }
    if (b->con_n == CON_LINES) {
        for (int i = 1; i < CON_LINES; i++) { s_copy(b->con[i - 1], CON_W, b->con[i]); b->con_err[i - 1] = b->con_err[i]; }
        b->con_n--;
    }
    s_copy(b->con[b->con_n], CON_W, msg);
    b->con_err[b->con_n] = (uint8_t)level;
    b->con_n++;
    if (level) {
        s_copy(b->status, sizeof b->status, "JS error (Ctrl+K - console): ");
        s_cat(b->status, sizeof b->status, msg);
        b->status_err = 1;
    }
    if (b->win) gui_window_invalidate_client(b->win);
}

static void host_alert(void *u, const char *msg) {
    br_t *b = br_of_host(u);
    s_copy(b->alert, sizeof b->alert, msg);
    b->alert_on = 1;
    if (b->win) gui_window_invalidate_client(b->win);
}

static void inv(br_t *b) { if (b->win) gui_window_invalidate_client(b->win); }

static int view_h(br_t *b) {
    int h = b->ch - TB_H - ST_H - (b->con_open ? CON_H : 0);
    return h < 20 ? 20 : h;
}

static void clamp_scroll(br_t *b) {
    int mx = b->pg ? b->pg->doc_h - view_h(b) : 0;
    if (mx < 0) mx = 0;
    if (b->scroll > mx) b->scroll = mx;
    if (b->scroll < 0) b->scroll = 0;
}

static void set_title(br_t *b) {
    s_copy(b->wtitle, sizeof b->wtitle, "Browser");
    if (b->pg && b->pg->title && b->pg->title[0]) { s_cat(b->wtitle, sizeof b->wtitle, ": "); s_cat(b->wtitle, sizeof b->wtitle, b->pg->title); }
}

static void relayout(br_t *b) {
    if (!b->pg) return;
    int vw = b->cw - 10;
    if (vw < 100) vw = 100;
    wpage_viewport(b->pg, vw, view_h(b));
    wpage_relayout_if_needed(b->pg, vw);
    if (b->pg->scroll_to >= 0) { b->scroll = b->pg->scroll_to; b->pg->scroll_to = -1; }
    clamp_scroll(b);
}

static void br_navigate(br_t *b, const char *url, int push);

static void show_error(br_t *b, const char *url, const char *why);
/* ---- фонове завантаження http(s): GUI не блокується ---- */
typedef struct {
    volatile int state;          /* 0 вільно, 1 працює, 2 готово */
    br_t        *owner;
    char         url[768];
    char        *buf;
    int          n;
    char         err[96];
    int          push;
    uint32_t     t0;
    wpage       *pg;            /* сторінка, яку збудувала задача */
} loadjob_t;
static loadjob_t job;
extern const char *volatile net_http_stage __attribute__((weak));

static void load_task(void) {
    job.pg = 0;
    job.n = load_resource(job.url, job.buf, (int)LOAD_MAX, job.err, sizeof job.err);
    if (job.n >= 0 && job.owner) {
        br_t *ob = job.owner;
        g_res_deadline = klog_uptime_ms() + 20000u;      /* на всі підресурси сторінки — 20 с */
        net_http_stage = "build";
        job.pg = wpage_new(&ob->host);                    /* HTML/CSS/JS + завантаження CSS/скриптів тут, а не в GUI */
        if (job.pg) {
            wpage_viewport(job.pg, ob->cw > 110 ? ob->cw - 10 : 100, view_h(ob));
            if (wpage_load(job.pg, job.buf, job.n, job.url) != 0) {
                wpage_free(job.pg); job.pg=0; job.n=-1;
                s_copy(job.err,sizeof job.err,"HTML/DOM initialization failed");
            }
        } else {
            job.n=-1; s_copy(job.err,sizeof job.err,"Not enough browser heap memory");
        }
    }
    g_res_deadline = 0;
    job.state = 2;
    task_exit();
}

static void br_finish(br_t *b, const char *url, char *buf, int n, const char *err, int push, wpage *npg) {
    b->home = 0;
    kfree(buf);
    if (n < 0) {
        if (npg) wpage_free(npg);
        show_error(b, url, err[0] ? err : "load failed");
    } else if (!npg) {
        show_error(b, url, "out of memory");
    } else {
        if (b->pg) wpage_free(b->pg);
        b->pg = npg;
    }
    s_copy(b->url, sizeof b->url, url);
    s_copy(b->urlbuf, sizeof b->urlbuf, url);
    b->url_len = s_len(b->urlbuf); b->url_cur = b->url_len;
    b->scroll = 0;
    b->alert_on = 0;
    set_title(b);
    if (b->win) gui_window_invalidate_title(b->win);
    relayout(b);
    if (!b->status_err) b->status[0] = 0;
    if (push) {
        if (b->hi + 1 < b->hn) b->hn = b->hi + 1;
        if (b->hn == HIST_MAX) { for (int i = 1; i < HIST_MAX; i++) s_copy(b->hist[i - 1], 768, b->hist[i]); b->hn--; }
        s_copy(b->hist[b->hn], 768, url);
        b->hi = b->hn; b->hn++;
    }
    inv(b);
}

static void show_error(br_t *b, const char *url, const char *why) {
    char *html = (char *)kmalloc(2048);
    if (!html) return;
    html[0] = 0;
    s_copy(html, 2048, "<html><head><meta charset='windows-1251'><title>Cannot open page</title></head><body style='font-family:sans-serif;padding:24px;background:#d9d9dc;color:#2b2b2e'><h1 style='color:#8a2f2f'>Cannot open page</h1><p><b>");
    add_escaped(html, 2048, url, s_len(url));
    s_cat(html, 2048, "</b></p><p>");
    add_escaped(html, 2048, why, s_len(why));
    s_cat(html, 2048, "</p><p><a href='about:home'>Home</a> | <a href='about:net'>Network status</a></p></body></html>");
    if (b->pg) wpage_free(b->pg);
    b->pg = wpage_new(&b->host);
    if (b->pg && wpage_load(b->pg, html, s_len(html), "about:error") != 0) { wpage_free(b->pg); b->pg=0; }
    if (!b->pg) { b->status_err=1; s_copy(b->status,sizeof b->status,why); }
    kfree(html);
}

/* DuckDuckGo віддає посилання виду //duckduckgo.com/l/?uddg=<URL>&rut=...
   Витягуємо справжню адресу з uddg і йдемо одразу на сайт. */
static int br_hexv(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void unwrap_ddg(char *url, int sz) {
    if (w_find(url, "duckduckgo.com/l/") < 0) return;
    int p = w_find(url, "uddg=");
    if (p < 0) return;
    p += 5;
    char out[768]; int o = 0;
    while (url[p] && url[p] != '&' && o < (int)sizeof out - 1) {
        if (url[p] == '%' && br_hexv(url[p + 1]) >= 0 && br_hexv(url[p + 2]) >= 0) {
            out[o++] = (char)(br_hexv(url[p + 1]) * 16 + br_hexv(url[p + 2]));
            p += 3;
        } else if (url[p] == '+') { out[o++] = ' '; p++; }
        else out[o++] = url[p++];
    }
    out[o] = 0;
    if (has_prefix(out, "http://") || has_prefix(out, "https://")) s_copy(url, sz, out);
}

static void br_navigate(br_t *b, const char *url_in, int push) {
    char url[768];
    if (b->url[0] && !has_prefix(url_in, "about:")) web_resolve_url(b->url, url_in, url, sizeof url);
    else s_copy(url, sizeof url, url_in);
    unwrap_ddg(url, sizeof url);

    b->status[0] = 0; b->status_err = 0;
    s_copy(b->status, sizeof b->status, "Loading ");
    s_cat(b->status, sizeof b->status, url);
    inv(b);

    char same_doc = 0;
    {
        int h = w_find(url, "#");
        if (h >= 0 && b->pg) {
            char base[768]; s_copy(base, sizeof base, url); base[h] = 0;
            char cur[768]; s_copy(cur, sizeof cur, b->url);
            int ch = w_find(cur, "#"); if (ch >= 0) cur[ch] = 0;
            if (w_eq(base, cur) && b->url[0]) same_doc = 1;
        }
    }
    if (same_doc) {
        int h = w_find(url, "#");
        int y = h >= 0 && url[h + 1] ? wpage_anchor_y(b->pg, url + h + 1) : 0;
        if (y >= 0) b->scroll = y;
        s_copy(b->url, sizeof b->url, url);
        s_copy(b->pg->url, sizeof b->pg->url, url);
        clamp_scroll(b);
        if (push) goto push_hist;
        inv(b);
        return;
    }

    if (w_eq(url, "about:home") || w_eq(url, "about:")) {
        if (b->pg) { wpage_free(b->pg); b->pg = 0; }
        b->home = 1;
        b->home_q[0] = 0; b->home_len = 0; b->home_cur = 0;
        s_copy(url, sizeof url, "about:home");
        goto done;
    }
    int was_home = b->home;
    b->home = 0;

    if (has_prefix(url, "http://") || has_prefix(url, "https://")) {
        if ((job.state == 2 || job.state == 4) && !job.owner) { kfree(job.buf); if (job.pg) wpage_free(job.pg); job.buf = 0; job.pg = 0; job.state = 0; }   /* залишок від закритого вікна */
        if (job.state != 0) {
            s_copy(b->status, sizeof b->status, "Still loading another page, please wait");
            b->home = was_home;
            inv(b);
            return;
        }
        /* Do not keep two complete page arenas in the kernel heap during navigation. */
        if (b->pg) { wpage_free(b->pg); b->pg=0; }
        char *jb = (char *)kmalloc(LOAD_MAX);
        if (!jb) { show_error(b, url, "out of memory"); goto done; }
        job.buf = jb; job.owner = b; job.push = push; job.n = 0; job.err[0] = 0; job.pg = 0;
        g_res_deadline = 0; g_res_name[0] = 0; b->con_n = 0;
        s_copy(job.url, sizeof job.url, url);
        job.t0 = klog_uptime_ms();
        job.state = 1;
        b->loading = 1;
        if (add_tasks(load_task, "http-load") < 0) {
            job.state = 0; job.owner = 0; b->loading = 0; kfree(jb);
            show_error(b, url, "cannot start the load task");
            goto done;
        }
        b->home = was_home;                       /* поки вантажиться — лишаємо те, що було на екрані */
        inv(b);
        return;                                   /* продовження — у br_tick, коли задача завершиться */
    }

    char err[96]; err[0] = 0;
    char *buf = (char *)kmalloc(LOAD_MAX);
    if (!buf) { show_error(b, url, "out of memory"); goto done; }
    int n = load_resource(url, buf, (int)LOAD_MAX, err, sizeof err);
    if (n < 0) {
        kfree(buf);
        show_error(b, url, err[0] ? err : "load failed");
    } else {
        if (b->pg) wpage_free(b->pg);
        b->pg = wpage_new(&b->host);
        if (!b->pg) { kfree(buf); show_error(b,url,"Not enough browser heap memory"); goto done; }
        b->con_n = 0;
        wpage_viewport(b->pg, b->cw > 110 ? b->cw - 10 : 100, view_h(b));
        int rc=wpage_load(b->pg, buf, n, url);
        kfree(buf);
        if(rc) show_error(b,url,"HTML/DOM initialization failed");
    }
done:
    s_copy(b->url, sizeof b->url, url);
    s_copy(b->urlbuf, sizeof b->urlbuf, url);
    b->url_len = s_len(b->urlbuf); b->url_cur = b->url_len;
    b->scroll = 0;
    b->alert_on = 0;
    set_title(b);
    if (b->win) {
        gui_window_invalidate_title(b->win);
    }
    relayout(b);
    if (!b->status_err) { b->status[0] = 0; }
push_hist:
    if (push) {
        if (b->hi + 1 < b->hn) b->hn = b->hi + 1;
        if (b->hn == HIST_MAX) { for (int i = 1; i < HIST_MAX; i++) s_copy(b->hist[i - 1], 768, b->hist[i]); b->hn--; }
        s_copy(b->hist[b->hn], 768, url);
        b->hi = b->hn; b->hn++;
    }
    inv(b);
}

static void br_back(br_t *b) { if (b->hi > 0) { b->hi--; char u[768]; s_copy(u, sizeof u, b->hist[b->hi]); br_navigate(b, u, 0); } }
static void br_fwd(br_t *b) { if (b->hi + 1 < b->hn) { b->hi++; char u[768]; s_copy(u, sizeof u, b->hist[b->hi]); br_navigate(b, u, 0); } }

/* Внутрішній текст — cp1251, а DuckDuckGo чекає UTF-8 у %XX. */
static unsigned br_cp1251_to_cp(unsigned c) {
    if (c < 0x80) return c;
    if (c >= 0xC0) return 0x410 + (c - 0xC0);
    switch (c) {
    case 0xA8: return 0x401; case 0xB8: return 0x451; case 0xAA: return 0x404; case 0xBA: return 0x454;
    case 0xB2: return 0x406; case 0xB3: return 0x456; case 0xAF: return 0x407; case 0xBF: return 0x457;
    case 0xA5: return 0x490; case 0xB4: return 0x491; case 0xA1: return 0x40E; case 0xA2: return 0x45E;
    case 0x96: return 0x2013; case 0x97: return 0x2014; case 0xB9: return 0x2116;
    case 0xAB: return 0xAB; case 0xBB: return 0xBB; case 0xA0: return ' ';
    }
    return '?';
}

static void br_pct(char *out, int *o, unsigned c) {
    static const char hex[] = "0123456789ABCDEF";
    out[(*o)++] = '%'; out[(*o)++] = hex[(c >> 4) & 15]; out[(*o)++] = hex[c & 15];
}

static void search_url(char *out, int sz, const char *q) {
    s_copy(out, sz, "https://lite.duckduckgo.com/lite/?q=");
    int o = s_len(out);
    for (int i = 0; q[i] && o < sz - 10; i++) {
        unsigned char c = (unsigned char)q[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') out[o++] = (char)c;
        else if (c == ' ') out[o++] = '+';
        else if (c < 0x80) br_pct(out, &o, c);
        else {
            unsigned cp = br_cp1251_to_cp(c);
            if (cp < 0x80) br_pct(out, &o, cp);
            else if (cp < 0x800) { br_pct(out, &o, 0xC0 | (cp >> 6)); br_pct(out, &o, 0x80 | (cp & 0x3F)); }
            else { br_pct(out, &o, 0xE0 | (cp >> 12)); br_pct(out, &o, 0x80 | ((cp >> 6) & 0x3F)); br_pct(out, &o, 0x80 | (cp & 0x3F)); }
        }
    }
    out[o] = 0;
}

static void go_typed(br_t *b) {
    char u[768];
    s_copy(u, sizeof u, b->urlbuf);
    int l = s_len(u);
    while (l > 0 && u[l - 1] == ' ') u[--l] = 0;
    if (!l) return;
    int has_scheme = 0;
    for (int i = 0; u[i]; i++) { if (u[i] == ':') { has_scheme = 1; break; } if (u[i] == '/' || u[i] == ' ') break; }
    if (!has_scheme && w_find(u, " ") >= 0) {
        char s[768]; search_url(s, sizeof s, u);
        b->url_focus = 0;
        br_navigate(b, s, 1);
        return;
    }
    if (!has_scheme && w_find(u, ".") > 0 &&
        !(ends_with_ci(u, ".html") || ends_with_ci(u, ".htm") || ends_with_ci(u, ".txt") || ends_with_ci(u, ".png") ||
          ends_with_ci(u, ".css") || ends_with_ci(u, ".js") || ends_with_ci(u, ".c") || ends_with_ci(u, ".h"))) {
        char t[768]; s_copy(t, sizeof t, "http://"); s_cat(t, sizeof t, u); s_copy(u, sizeof u, t);
    } else if (!has_scheme && w_find(u, ".") < 0 && w_find(u, "/") < 0 && !has_prefix(u, "about")) {
        char s[768]; search_url(s, sizeof s, u);          /* одне слово без крапки — теж пошук */
        b->url_focus = 0;
        br_navigate(b, s, 1);
        return;
    }
    b->url_focus = 0;
    br_navigate(b, u, 1);
}

static void g_rect(void *u, int x, int y, int w, int h, uint32_t c) { (void)u; gui_draw_rect(x, y, w, h, c); }
static void g_text(void *u, int x, int y, const char *s, int n, uint32_t c) {
    (void)u;
    /* Беремо згладжений системний гліф FONT_UI і підганяємо до браузерної
       клітинки 8x18, щоб не змінювати метрики верстки та інші файли. */
    for (int i = 0; i < n; i++) {
        const uint8_t *glyph = font_ui_aa[(uint8_t)s[i]];
        for (int row = 0; row < 18; row++) {
            int sy = row * UI_FH / 18;
            int col = 0;
            while (col < 8) {
                int sx = col * UI_FW / 8;
                if (glyph[sy * UI_FW + sx] < 128) { col++; continue; }
                int start = col++;
                while (col < 8) {
                    sx = col * UI_FW / 8;
                    if (glyph[sy * UI_FW + sx] < 128) break;
                    col++;
                }
                gui_draw_rect(x + i * 8 + start, y + row, col - start, 1, c);
            }
        }
    }
}

static void g_text_px(void *u, int x, int y,
                      const char *s, int n, uint32_t color,
                      int px, int bold)
{
    (void)u;

    int cw = (12 * px + 12) / 24;
    if (cw < 1) cw = 1;

    for (int i = 0; i < n; i++) {
        int gx = x + i * cw;
        gui_draw_char_font_scaled(gx, y, s[i], color, FONT_UI, cw, px);

        if (bold)
            gui_draw_char_font_scaled(gx + 1, y, s[i],
                                      color, FONT_UI, cw, px);
    }
}

static void g_image(void *u, int x, int y, int w, int h, const uint32_t *px, int sw, int sh) {
    (void)u; gui_draw_image(x, y, w, h, px, sw, sh);
}

static void draw_str(int x, int y, const char *s, int maxc, uint32_t c) {
    for (int i = 0; s[i] && i < maxc; i++) gui_draw_char(x + i * 8, y, s[i], c);
}

static void draw_button(int x, int y, int w, int h, const char *label, int enabled) {
    gui_draw_rect(x, y, w, h, enabled ? C_BTN : C_BTN_D);
    if (enabled) {
        gui_draw_rect(x, y, w, 1, C_BTN_HI);
        gui_draw_rect(x, y, 1, h, C_BTN_HI);
        gui_draw_rect(x, y + h - 1, w, 1, C_BTN_LO);
        gui_draw_rect(x + w - 1, y, 1, h, C_BTN_LO);
    }
    draw_str(x + (w - s_len(label) * 8) / 2, y + (h - 18) / 2, label, 8, enabled ? C_TXT : C_OFF);
}

#define C_HOME      0x2F2F32
#define C_FIELD     0x3E3E42
#define HOME_TILES  3

typedef struct {
    int s, logo_x, logo_y, sub_y;
    int sx, sy, sw, sh;
    int b1x, b2x, by, bw, bh;
    int tx[HOME_TILES], ty, tw, th;
    int hint_y;
} hg_t;

static const uint8_t HOME_GLYPH[6][7] = {
    {17, 27, 21, 21, 17, 17, 17},
    {31, 16, 16, 30, 16, 16, 31},
    {30, 17, 17, 30, 20, 18, 17},
    {30, 17, 17, 17, 17, 17, 30},
    {31, 16, 16, 30, 16, 16, 31},
    {17, 25, 21, 19, 17, 17, 17},
};
static const uint32_t HOME_LOGO_C[6] = { 0xF2F2F4, 0xC9CED6, 0xA9B8CC, 0xF2F2F4, 0xC9CED6, 0xA9B8CC };
static const char *const HOME_TILE_NAME[HOME_TILES] = { "Network", "USB drive", "Console" };
static const char *const HOME_TILE_ICON[HOME_TILES] = { "N", "U", ">_" };

static int in_box(int x, int y, int bx, int by, int bw, int bh) { return x >= bx && y >= by && x < bx + bw && y < by + bh; }

static void home_geom(br_t *b, hg_t *g) {
    int vh = view_h(b), cw = b->cw;
    g->s = cw >= 560 ? 6 : 4;
    g->sw = cw - 48; if (g->sw > 540) g->sw = 540; if (g->sw < 120) g->sw = 120;
    g->sh = 38;
    g->bw = 120; g->bh = 32;
    g->tw = 96;  g->th = 64;
    int logo_h = 7 * g->s;
    int total = logo_h + 10 + 18 + 28 + g->sh + 22 + g->bh + 34 + g->th;
    int y = TB_H + (vh - total) / 3;
    if (y < TB_H + 10) y = TB_H + 10;
    g->logo_x = (cw - 40 * g->s) / 2;
    g->logo_y = y;           y += logo_h + 10;
    g->sub_y  = y;           y += 18 + 28;
    g->sx = (cw - g->sw) / 2; g->sy = y; y += g->sh + 22;
    g->b1x = cw / 2 - g->bw - 6; g->b2x = cw / 2 + 6; g->by = y; y += g->bh + 34;
    int tot = HOME_TILES * g->tw + (HOME_TILES - 1) * 16;
    int x0 = (cw - tot) / 2;
    for (int i = 0; i < HOME_TILES; i++) g->tx[i] = x0 + i * (g->tw + 16);
    g->ty = y;
    g->hint_y = TB_H + vh - 26;
}

static void rrect(int x, int y, int w, int h, uint32_t fill, uint32_t border) {
    gui_draw_rect(x + 2, y, w - 4, h, border);
    gui_draw_rect(x, y + 2, w, h - 4, border);
    gui_draw_rect(x + 2, y + 1, w - 4, h - 2, fill);
    gui_draw_rect(x + 1, y + 2, w - 2, h - 4, fill);
}

static void draw_center(int cx, int cw, int y, const char *s, uint32_t c) {
    int w = s_len(s) * 8;
    draw_str(cx + (cw - w) / 2, y, s, 200, c);
}

static void home_paint(br_t *b, int cx, int cy, int cw, int vh) {
    hg_t g;
    home_geom(b, &g);
    gui_draw_rect(cx, cy + TB_H, cw, vh, C_HOME);

    for (int i = 0; i < 6; i++) {
        int lx = cx + g.logo_x + i * 7 * g.s, ly = cy + g.logo_y;
        for (int r = 0; r < 7; r++)
            for (int c = 0; c < 5; c++)
                if (HOME_GLYPH[i][r] & (16 >> c))
                    gui_draw_rect(lx + c * g.s, ly + r * g.s, g.s, g.s, HOME_LOGO_C[i]);
    }
    draw_center(cx, cw, cy + g.sub_y, "MerdenOS Browser", C_DIM);

    int focus = !b->url_focus;
    rrect(cx + g.sx, cy + g.sy, g.sw, g.sh, C_FIELD, focus ? C_ACC : C_BTN_HI);
    int ix = cx + g.sx + 14, iy = cy + g.sy + (g.sh - 14) / 2;
    rrect(ix, iy, 10, 10, C_FIELD, C_DIM);
    gui_draw_rect(ix + 9, iy + 9, 2, 2, C_DIM);
    gui_draw_rect(ix + 11, iy + 11, 2, 2, C_DIM);
    int maxc = (g.sw - 36 - 14) / 8, start = 0;
    if (b->home_cur > maxc - 1) start = b->home_cur - (maxc - 1);
    int ty = cy + g.sy + (g.sh - 18) / 2;
    if (b->home_len) draw_str(cx + g.sx + 36, ty, b->home_q + start, maxc, C_TXT);
    else draw_str(cx + g.sx + 36, ty, "Search or type an address", maxc, C_OFF);
    if (focus && (((klog_uptime_ms() / 500) & 1) == 0))
        gui_draw_rect(cx + g.sx + 36 + (b->home_cur - start) * 8, ty, 1, 18, C_ACC);

    rrect(cx + g.b1x, cy + g.by, g.bw, g.bh, C_BTN, C_BTN_HI);
    draw_str(cx + g.b1x + (g.bw - 6 * 8) / 2, cy + g.by + (g.bh - 18) / 2, "Search", 8, C_TXT);
    rrect(cx + g.b2x, cy + g.by, g.bw, g.bh, C_BTN, C_BTN_HI);
    draw_str(cx + g.b2x + (g.bw - 9 * 8) / 2, cy + g.by + (g.bh - 18) / 2, "Open file", 9, C_TXT);

    for (int i = 0; i < HOME_TILES; i++) {
        int x = cx + g.tx[i], y = cy + g.ty;
        rrect(x, y, g.tw, g.th, C_BTN_D, C_BTN);
        rrect(x + (g.tw - 28) / 2, y + 8, 28, 28, C_HOME, C_BTN_HI);
        int iw = s_len(HOME_TILE_ICON[i]) * 8;
        draw_str(x + (g.tw - iw) / 2, y + 8 + 5, HOME_TILE_ICON[i], 4, C_ACC);
        draw_center(x, g.tw, y + g.th - 22, HOME_TILE_NAME[i], C_TXT);
    }

    draw_center(cx, cw, cy + g.hint_y, "Enter - search   Ctrl+L - address bar   Ctrl+K - console", C_OFF);
}

static void home_go(br_t *b) {
    char q[128];
    s_copy(q, sizeof q, b->home_q);
    int l = s_len(q);
    while (l > 0 && q[l - 1] == ' ') q[--l] = 0;
    if (!l) return;
    int scheme = 0;
    for (int i = 0; q[i]; i++) { if (q[i] == ':') { scheme = 1; break; } if (q[i] == '/' || q[i] == ' ') break; }
    int space = w_find(q, " ") >= 0;
    if (!space && (scheme || w_find(q, ".") > 0)) {
        s_copy(b->urlbuf, sizeof b->urlbuf, q);
        go_typed(b);
        return;
    }
    char u[768];
    search_url(u, sizeof u, q);
    br_navigate(b, u, 1);
}

static void home_open_file(br_t *b) {
    s_copy(b->urlbuf, sizeof b->urlbuf, "usb0:/");
    b->url_len = s_len(b->urlbuf); b->url_cur = b->url_len;
    b->url_focus = 1;
    inv(b);
}

static void home_key(br_t *b, const gui_key_t *k) {
    int c = k->code;
    if (c == GUI_KEY_ENTER) { home_go(b); return; }
    if (c == GUI_KEY_ESC) {
        if (b->home_len) { b->home_q[0] = 0; b->home_len = 0; b->home_cur = 0; inv(b); }
        else gui_window_request_close(b->win);
        return;
    }
    if (c == GUI_KEY_LEFT) { if (b->home_cur > 0) b->home_cur--; }
    else if (c == GUI_KEY_RIGHT) { if (b->home_cur < b->home_len) b->home_cur++; }
    else if (c == GUI_KEY_HOME) b->home_cur = 0;
    else if (c == GUI_KEY_END) b->home_cur = b->home_len;
    else if (c == GUI_KEY_BACKSPACE) {
        if (b->home_cur > 0) { for (int i = b->home_cur - 1; i < b->home_len; i++) b->home_q[i] = b->home_q[i + 1]; b->home_cur--; b->home_len--; }
    } else if (c == GUI_KEY_DELETE) {
        if (b->home_cur < b->home_len) { for (int i = b->home_cur; i < b->home_len; i++) b->home_q[i] = b->home_q[i + 1]; b->home_len--; }
    } else if (c >= 32 && c < 256 && !k->ctrl && b->home_len < 120) {
        for (int i = b->home_len; i >= b->home_cur; i--) b->home_q[i + 1] = b->home_q[i];
        b->home_q[b->home_cur++] = (char)c; b->home_len++;
    }
    inv(b);
}

static void home_click(br_t *b, int x, int y) {
    hg_t g;
    home_geom(b, &g);
    if (in_box(x, y, g.sx, g.sy, g.sw, g.sh)) {
        int maxc = (g.sw - 36 - 14) / 8, start = b->home_cur > maxc - 1 ? b->home_cur - (maxc - 1) : 0;
        int c = (x - g.sx - 36) / 8 + start;
        if (c < 0) c = 0;
        if (c > b->home_len) c = b->home_len;
        b->home_cur = c;
        inv(b);
        return;
    }
    if (in_box(x, y, g.b1x, g.by, g.bw, g.bh)) { home_go(b); return; }
    if (in_box(x, y, g.b2x, g.by, g.bw, g.bh)) { home_open_file(b); return; }
    for (int i = 0; i < HOME_TILES; i++) {
        if (!in_box(x, y, g.tx[i], g.ty, g.tw, g.th)) continue;
        if (i == 0) br_navigate(b, "about:net", 1);
        else if (i == 1) home_open_file(b);
        else { b->con_open = !b->con_open; clamp_scroll(b); inv(b); }
        return;
    }
    inv(b);
}

static void br_paint(gui_window_t *win, int cx, int cy, int cw, int ch, void *ctx) {
    (void)win;
    br_t *b = (br_t *)ctx;
    b->cw = cw; b->ch = ch;
    int vh = view_h(b);
    relayout(b);

    if (b->home) home_paint(b, cx, cy, cw, vh);
    else if (b->pg) {
       web_gfx_t g = {
        .rect = g_rect,
        .text = g_text,
        .text_px = g_text_px,
        .image = g_image,
        .user = 0
        };
        wpage_paint(b->pg, &g, cx, cy + TB_H, cw - 10, vh, b->scroll);
        int track_x = cx + cw - 10;
        gui_draw_rect(track_x, cy + TB_H, 10, vh, C_ST);
        int dh = b->pg->doc_h;
        if (dh > vh) {
            int th = vh * vh / dh; if (th < 20) th = 20;
            int ty = (vh - th) * b->scroll / (dh - vh);
            gui_draw_rect(track_x + 2, cy + TB_H + ty, 6, th, C_OFF);
            gui_draw_rect(track_x + 3, cy + TB_H + ty + 1, 4, th - 2, C_DIM);
        }
    } else gui_draw_rect(cx, cy + TB_H, cw, vh, 0xD9D9DC);

    if (b->con_open) {
        int y0 = cy + TB_H + vh;
        gui_draw_rect(cx, y0, cw, CON_H, C_CON);
        gui_draw_rect(cx, y0, cw, 1, C_ACC);
        for (int i = 0; i < b->con_n; i++) draw_str(cx + 6, y0 + 4 + i * 18, b->con[i], (cw - 12) / 8, b->con_err[i] ? C_ERR : C_CON_OK);
        if (!b->con_n) draw_str(cx + 6, y0 + 4, "console.log(...) appears here", 60, C_DIM);
    }

    int sy = cy + ch - ST_H;
    gui_draw_rect(cx, sy, cw, ST_H, C_ST);
    gui_draw_rect(cx, sy, cw, 1, C_SEP);
    draw_str(cx + 6, sy + 2, b->status[0] ? b->status : (b->pg && b->pg->title ? b->pg->title : ""), (cw - 12) / 8, b->status_err ? C_ERR : C_DIM);

    gui_draw_rect(cx, cy, cw, TB_H, C_TB);
    gui_draw_rect(cx, cy + TB_H - 1, cw, 1, C_SEP);
    draw_button(cx + 6, cy + 5, 28, 24, "<", b->hi > 0);
    draw_button(cx + 38, cy + 5, 28, 24, ">", b->hi + 1 < b->hn);
    draw_button(cx + 70, cy + 5, 28, 24, "R", 1);
    draw_button(cx + 102, cy + 5, 28, 24, "H", 1);
    int ux = cx + 136, uw = cw - 142;
    gui_draw_rect(ux, cy + 5, uw, 24, b->url_focus ? C_ACC : C_BTN_LO);
    gui_draw_rect(ux + 1, cy + 6, uw - 2, 22, C_URL);
    int maxc = (uw - 12) / 8, start = 0;
    if (b->url_focus && b->url_cur > maxc - 1) start = b->url_cur - (maxc - 1);
    draw_str(ux + 6, cy + 8, (b->url_focus ? b->urlbuf : b->url) + start, maxc, C_TXT);
    if (b->url_focus && (((klog_uptime_ms() / 500) & 1) == 0))
        gui_draw_rect(ux + 6 + (b->url_cur - start) * 8, cy + 8, 1, 18, C_ACC);

    if (b->alert_on) {
        int bw = cw - 80; if (bw > 520) bw = 520; if (bw < 160) bw = cw - 8;
        int bx = cx + (cw - bw) / 2, by = cy + TB_H + 30;
        gui_draw_rect(bx - 2, by - 2, bw + 4, 84, C_SEP);
        gui_draw_rect(bx - 1, by - 1, bw + 2, 82, C_BTN_HI);
        gui_draw_rect(bx, by, bw, 80, C_TB);
        draw_str(bx + 10, by + 8, "This page says:", 30, C_DIM);
        draw_str(bx + 10, by + 30, b->alert, (bw - 20) / 8, C_TXT);
        draw_str(bx + 10, by + 54, "[Enter] OK", 20, C_ACC);
    }
}

static void br_resize(gui_window_t *win, int cw, int ch, void *ctx) {
    (void)win;
    br_t *b = (br_t *)ctx;
    b->cw = cw; b->ch = ch;
    if (b->pg) b->pg->need_layout = 1;
    relayout(b);
}

static void url_key(br_t *b, const gui_key_t *k) {
    int c = k->code;
    if (c == GUI_KEY_ENTER) { go_typed(b); return; }
    if (c == GUI_KEY_ESC) { b->url_focus = 0; s_copy(b->urlbuf, sizeof b->urlbuf, b->url); b->url_len = s_len(b->urlbuf); inv(b); return; }
    if (c == GUI_KEY_LEFT) { if (b->url_cur > 0) b->url_cur--; }
    else if (c == GUI_KEY_RIGHT) { if (b->url_cur < b->url_len) b->url_cur++; }
    else if (c == GUI_KEY_HOME) b->url_cur = 0;
    else if (c == GUI_KEY_END) b->url_cur = b->url_len;
    else if (c == GUI_KEY_BACKSPACE) {
        if (b->url_cur > 0) { for (int i = b->url_cur - 1; i < b->url_len; i++) b->urlbuf[i] = b->urlbuf[i + 1]; b->url_cur--; b->url_len--; }
    } else if (c == GUI_KEY_DELETE) {
        if (b->url_cur < b->url_len) { for (int i = b->url_cur; i < b->url_len; i++) b->urlbuf[i] = b->urlbuf[i + 1]; b->url_len--; }
    } else if (c >= 32 && c < 256 && !k->ctrl && b->url_len < 760) {
        for (int i = b->url_len; i >= b->url_cur; i--) b->urlbuf[i + 1] = b->urlbuf[i];
        b->urlbuf[b->url_cur++] = (char)c; b->url_len++;
    }
    inv(b);
}

static void scroll_by(br_t *b, int d) {
    int old = b->scroll;
    b->scroll += d;
    clamp_scroll(b);
    if (b->scroll != old) inv(b);
}

static void br_key(gui_window_t *win, const gui_key_t *k, void *ctx) {
    (void)win;
    br_t *b = (br_t *)ctx;
    int c = k->code;

    if (b->alert_on) {
        if (c == GUI_KEY_ENTER || c == GUI_KEY_ESC || c == ' ') { b->alert_on = 0; inv(b); }
        return;
    }
    if (k->ctrl && (c == 'l' || c == 'L')) { b->url_focus = 1; b->url_cur = b->url_len; inv(b); return; }
    if (k->ctrl && (c == 'r' || c == 'R')) { char u[768]; s_copy(u, sizeof u, b->url); br_navigate(b, u, 0); return; }
    if (k->ctrl && (c == 'k' || c == 'K')) { b->con_open = !b->con_open; clamp_scroll(b); inv(b); return; }
    if (k->alt && c == GUI_KEY_LEFT) { br_back(b); return; }
    if (k->alt && c == GUI_KEY_RIGHT) { br_fwd(b); return; }
    if (b->url_focus) { url_key(b, k); return; }
    if (b->home) { home_key(b, k); return; }

    if (b->pg && wpage_key(b->pg, c, k->ctrl)) {
        if (b->pg->nav_pending) { b->pg->nav_pending = 0; char u[768]; s_copy(u, sizeof u, b->pg->nav_url); br_navigate(b, u, 1); return; }
        relayout(b);
        if (b->pg->focus && b->pg->focus->bh_ > 0) {
            int fy = b->pg->focus->by, vh = view_h(b);
            if (fy < b->scroll) b->scroll = fy - 10;
            else if (fy + b->pg->focus->bh_ > b->scroll + vh) b->scroll = fy + b->pg->focus->bh_ - vh + 10;
            clamp_scroll(b);
        }
        inv(b);
        return;
    }
    if (b->pg && b->pg->nav_pending) { b->pg->nav_pending = 0; char u[768]; s_copy(u, sizeof u, b->pg->nav_url); br_navigate(b, u, 1); return; }
    int vh = view_h(b);
    switch (c) {
    case GUI_KEY_UP: scroll_by(b, -40); break;
    case GUI_KEY_DOWN: scroll_by(b, 40); break;
    case GUI_KEY_PGUP: scroll_by(b, -(vh - 30)); break;
    case GUI_KEY_PGDN: case ' ': scroll_by(b, vh - 30); break;
    case GUI_KEY_HOME: b->scroll = 0; inv(b); break;
    case GUI_KEY_END: b->scroll = 1 << 28; clamp_scroll(b); inv(b); break;
    case GUI_KEY_BACKSPACE: br_back(b); break;
    case GUI_KEY_ESC: gui_window_request_close(b->win); break;
    default: break;
    }
    if (b->pg) { relayout(b); inv(b); }
}

static void br_click(gui_window_t *win, int x, int y, void *ctx) {
    (void)win;
    br_t *b = (br_t *)ctx;
    if (b->alert_on) { b->alert_on = 0; inv(b); return; }
    if (y < TB_H) {
        if (in_box(x, y, 6, 5, 28, 24)) { br_back(b); return; }
        if (in_box(x, y, 38, 5, 28, 24)) { br_fwd(b); return; }
        if (in_box(x, y, 70, 5, 28, 24)) { char u[768]; s_copy(u, sizeof u, b->url); br_navigate(b, u, 0); return; }
        if (in_box(x, y, 102, 5, 28, 24)) { br_navigate(b, "about:home", 1); return; }
        if (x >= 136) {
            b->url_focus = 1;
            int c = (x - 136 - 6) / 8;
            int maxc = (b->cw - 142 - 12) / 8, start = b->url_cur > maxc - 1 ? b->url_cur - (maxc - 1) : 0;
            c += start;
            if (c < 0) c = 0;
            if (c > b->url_len) c = b->url_len;
            b->url_cur = c;
            inv(b);
        }
        return;
    }
    int vh = view_h(b);
    if (y >= TB_H + vh) return;
    b->url_focus = 0;
    if (b->home) { home_click(b, x, y); return; }
    if (!b->pg) return;
    if (x >= b->cw - 10) {
        int dh = b->pg->doc_h;
        if (dh > vh) { b->scroll = (y - TB_H - vh / 8) * dh / vh; clamp_scroll(b); inv(b); }
        return;
    }
    int nav = wpage_click(b->pg, x, y - TB_H + b->scroll);
    if (nav || b->pg->nav_pending) {
        b->pg->nav_pending = 0;
        char u[768]; s_copy(u, sizeof u, b->pg->nav_url);
        br_navigate(b, u, 1);
        return;
    }
    relayout(b);
    inv(b);
}

static void br_wheel(gui_window_t *win, int delta, void *ctx) {
    (void)win;
    br_t *b = (br_t *)ctx;
    scroll_by(b, -delta * 54);
}

static void br_tick(gui_window_t *win, void *ctx) {
    (void)win;
    br_t *b = (br_t *)ctx;
    if (b->loading && job.owner == b && job.state == 2) {
        /* дані отримано; даємо GUI один кадр, щоб показати "Parsing", і лише потім розбираємо сторінку */
        char num[12]; int k = 0; uint32_t v = job.n > 0 ? (uint32_t)job.n : 0;
        if (!v) num[k++] = '0';
        while (v && k < 11) { num[k++] = (char)('0' + v % 10); v /= 10; }
        char nb[12]; for (int i = 0; i < k; i++) nb[i] = num[k - 1 - i]; nb[k] = 0;
        b->status[0] = 0;
        s_copy(b->status, sizeof b->status, "Received ");
        s_cat(b->status, sizeof b->status, nb);
        s_cat(b->status, sizeof b->status, " bytes, page built, laying out...");
        job.state = 4;
        inv(b);
        return;
    }
    if (b->loading && job.owner == b && job.state == 4) {
        char url[768], err[96];
        s_copy(url, sizeof url, job.url);
        s_copy(err, sizeof err, job.err);
        char *jb = job.buf; int jn = job.n, jp = job.push; wpage *jpg = job.pg;
        job.buf = 0; job.pg = 0; job.owner = 0; job.state = 0;
        b->loading = 0;
        br_finish(b, url, jb, jn, err, jp, jpg);
        return;
    }
    if (b->loading) {                               /* показуємо, що саме зараз робить мережа */
        static uint32_t last_key;
        uint32_t sec = (klog_uptime_ms() - job.t0) / 1000;
        const char *st = (&net_http_stage && net_http_stage) ? net_http_stage : "";
        uint32_t key = sec * 16 + (uint32_t)(st[0] & 15) + (uint32_t)(st[1] & 15) * 3 + (uint32_t)(g_res_name[0] & 7) * 7 + (uint32_t)(g_res_name[1] & 7);
        if (key != last_key) {
            last_key = key;
            char num[12]; int k = 0; uint32_t v = sec;
            if (!v) num[k++] = '0';
            while (v && k < 11) { num[k++] = (char)('0' + v % 10); v /= 10; }
            char nb[12]; for (int i = 0; i < k; i++) nb[i] = num[k - 1 - i]; nb[k] = 0;
            b->status[0] = 0;
            s_copy(b->status, sizeof b->status, "Loading: ");
            s_cat(b->status, sizeof b->status, st);
            s_cat(b->status, sizeof b->status, " ");
            s_cat(b->status, sizeof b->status, nb);
            s_cat(b->status, sizeof b->status, "s  ");
            char host[60]; s_copy(host, sizeof host, g_res_name[0] ? g_res_name : job.url);
            s_cat(b->status, sizeof b->status, host);
            inv(b);
        }
        return;
    }
    if (b->home) {
        uint32_t ph = klog_uptime_ms() / 500;
        if (ph != b->blink_phase) { b->blink_phase = ph; inv(b); }
        return;
    }
    if (!b->pg) return;
    wpage_tick(b->pg);
    if (b->pg->nav_pending) {
        b->pg->nav_pending = 0;
        char u[768]; s_copy(u, sizeof u, b->pg->nav_url);
        br_navigate(b, u, 1);
        return;
    }
    uint32_t ph = klog_uptime_ms() / 500;
    if ((b->pg->focus || b->url_focus) && ph != b->blink_phase) { b->blink_phase = ph; b->pg->changed = 1; }
    if (b->pg->changed) {
        b->pg->changed = 0;
        relayout(b);
        inv(b);
    }
}

static void br_close(gui_window_t *win, void *ctx) {
    (void)win;
    br_t *b = (br_t *)ctx;
    if (job.owner == b) job.owner = 0;
    b->loading = 0;
    if (b->pg) { wpage_free(b->pg); b->pg = 0; }
    b->used = 0;
    b->win = 0;
}

static const gui_ops_t br_ops = {
    .paint  = br_paint,
    .resize = br_resize,
    .key    = br_key,
    .click  = br_click,
    .wheel  = br_wheel,
    .close  = br_close,
    .tick   = br_tick,
};

gui_window_t *gui_browser_open(const char *url) {
    br_t *b = 0;
    for (int i = 0; i < BR_COUNT; i++) if (!brs[i].used) { b = &brs[i]; break; }
    if (!b) return 0;
    uint8_t *z = (uint8_t *)b;
    for (unsigned i = 0; i < sizeof *b; i++) z[i] = 0;
    b->used = 1;
    b->host.fetch = host_fetch;
    b->host.alert = host_alert;
    b->host.log = host_log;
    b->host.now_ms = host_now;
    b->host.load_image = host_image;
    b->host.user = b;
    s_copy(b->wtitle, sizeof b->wtitle, "Browser");
    b->cw = 760; b->ch = 520;
    gui_window_t *win = gui_window_create(100, 50, 900, 640, b->wtitle);
    if (!win) { b->used = 0; return 0; }
    b->win = win;
    gui_window_set_icon(win, GUI_ICON_APP);
    gui_window_set_ops(win, &br_ops, b);
    gui_window_focus(win);
    br_navigate(b, (url && url[0]) ? url : "about:home", 1);
    return win;
}
