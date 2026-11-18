/*
 * web_svg.c - small SVG rasterizer for the MerdenOS browser.
 *
 * Output: ARGB (0xAARRGGBB, straight alpha) pixels, same format as png_load().
 * Supported : <svg> (width/height/viewBox), g, a, path (M L H V C S Q T A Z, abs+rel),
 *             rect (rx/ry), circle, ellipse, line, polyline, polygon,
 *             fill / fill-opacity / fill-rule / stroke / stroke-width / stroke-opacity / opacity,
 *             transform (matrix translate scale rotate skewX skewY), style="" and <style> .class rules,
 *             display:none.
 * Not supported: gradients (fallback gray), clip/mask/filter, <use>, <text>, <image>, dashes, markers.
 * No libc/libm: sqrt/sin/cos/atan2 are implemented here.
 */
#include <stdint.h>
#include <stddef.h>
#include "web.h"

#define SVG_MAX_SIDE   640
#define SVG_MAX_PTS    12000
#define SVG_MAX_SUB    256
#define SVG_STACK      32
#define SVG_MAX_CLASS  64

/* ---------- tiny math ---------- */
#define PI_    3.14159265358979323846
static double d_abs(double x) { return x < 0 ? -x : x; }
static double d_min(double a, double b) { return a < b ? a : b; }
static double d_max(double a, double b) { return a > b ? a : b; }
static double d_sqrt(double x) {
    if (x <= 0) return 0;
    double g = x > 1 ? x / 2 : 1;
    for (int i = 0; i < 30; i++) g = 0.5 * (g + x / g);
    return g;
}
static double d_sin(double x) {
    while (x > PI_) x -= 2 * PI_;
    while (x < -PI_) x += 2 * PI_;
    double x2 = x * x, t = x, s = x;
    for (int i = 1; i < 9; i++) { t *= -x2 / ((2 * i) * (2 * i + 1)); s += t; }
    return s;
}
static double d_cos(double x) { return d_sin(x + PI_ / 2); }
static double d_atan_u(double z) {   /* |z| <= 1 */
    double z2 = z * z;
    return z * (0.9998660 + z2 * (-0.3302995 + z2 * (0.1801410 + z2 * (-0.0851330 + z2 * 0.0208351))));
}
static double d_atan2(double y, double x) {
    if (x == 0 && y == 0) return 0;
    double ax = d_abs(x), ay = d_abs(y), a;
    if (ay <= ax) a = d_atan_u(ay / ax); else a = PI_ / 2 - d_atan_u(ax / ay);
    if (x < 0) a = PI_ - a;
    return y < 0 ? -a : a;
}

/* ---------- state ---------- */
typedef struct {
    double m[6];                 /* a b c d e f */
    int    fill_on, stroke_on;
    uint32_t fill_rgb, stroke_rgb;
    double fop, sop, op, sw;
    int    evenodd, hidden;
} gstate;

typedef struct { char name[24]; const char *decl; int dlen; } cls_t;

typedef struct {
    int w, h;
    uint32_t *px;
    float *acc;                  /* (w+3)*h */
    int ymin, ymax;
    double *pts;                 /* x,y pairs, device space */
    int npts;
    int sub_start[SVG_MAX_SUB], sub_closed[SVG_MAX_SUB], nsub;
    double cx, cy, sx, sy, lcx, lcy; /* current point (user), subpath start, last control */
    int    lastcmd;
    double scale;
    cls_t  cls[SVG_MAX_CLASS]; int ncls;
    gstate st[SVG_STACK]; int sp;
} R;

/* ---------- matrices ---------- */
static void mat_mul(double *r, const double *p, const double *q) {   /* r = p o q */
    double a = p[0] * q[0] + p[2] * q[1], b = p[1] * q[0] + p[3] * q[1];
    double c = p[0] * q[2] + p[2] * q[3], d = p[1] * q[2] + p[3] * q[3];
    double e = p[0] * q[4] + p[2] * q[5] + p[4], f = p[1] * q[4] + p[3] * q[5] + p[5];
    r[0] = a; r[1] = b; r[2] = c; r[3] = d; r[4] = e; r[5] = f;
}
static void tx(const gstate *s, double x, double y, double *ox, double *oy) {
    *ox = s->m[0] * x + s->m[2] * y + s->m[4];
    *oy = s->m[1] * x + s->m[3] * y + s->m[5];
}

/* ---------- number / text helpers ---------- */
static int is_ws(int c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == ','; }
static int is_dig(int c) { return c >= '0' && c <= '9'; }

static const char *num(const char *p, const char *e, double *out) {
    while (p < e && is_ws(*p)) p++;
    if (p >= e) return 0;
    const char *s = p;
    int neg = 0;
    if (*p == '-' || *p == '+') { neg = *p == '-'; p++; }
    double v = 0; int any = 0;
    while (p < e && is_dig(*p)) { v = v * 10 + (*p - '0'); p++; any = 1; }
    if (p < e && *p == '.') {
        p++; double f = 0.1;
        while (p < e && is_dig(*p)) { v += (*p - '0') * f; f /= 10; p++; any = 1; }
    }
    (void)s;
    if (!any) return 0;
    if (p < e && (*p == 'e' || *p == 'E') && p + 1 < e && (is_dig(p[1]) || ((p[1] == '-' || p[1] == '+') && p + 2 < e && is_dig(p[2])))) {
        p++; int en = 0, ex = 0;
        if (*p == '-' || *p == '+') { en = *p == '-'; p++; }
        while (p < e && is_dig(*p)) { ex = ex * 10 + (*p - '0'); p++; }
        double m = 1; for (int i = 0; i < ex && i < 40; i++) m *= 10;
        v = en ? v / m : v * m;
    }
    *out = neg ? -v : v;
    return p;
}

static int lc(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }
static int ci_eq(const char *a, int an, const char *b) {
    int i = 0;
    for (; i < an && b[i]; i++) if (lc(a[i]) != lc(b[i])) return 0;
    return i == an && !b[i];
}

/* find attribute `name` in tag text [ts,te); returns value length or -1 */
static int attr(const char *ts, const char *te, const char *name, const char **val) {
    const char *p = ts;
    while (p < te && !is_ws(*p) && *p != '>' && *p != '/') p++;   /* skip tag name */
    while (p < te) {
        while (p < te && (is_ws(*p) || *p == '/')) p++;
        if (p >= te || *p == '>') break;
        const char *ns = p;
        while (p < te && !is_ws(*p) && *p != '=' && *p != '>' && *p != '/') p++;
        int nl = (int)(p - ns);
        while (p < te && is_ws(*p) && *p != ',') p++;
        if (p < te && *p == '=') {
            p++;
            while (p < te && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) p++;
            const char *vs; int vl;
            if (p < te && (*p == '"' || *p == '\'')) {
                char q = *p++; vs = p;
                while (p < te && *p != q) p++;
                vl = (int)(p - vs); if (p < te) p++;
            } else {
                vs = p;
                while (p < te && !is_ws(*p) && *p != '>') p++;
                vl = (int)(p - vs);
            }
            if (ci_eq(ns, nl, name)) { *val = vs; return vl; }
        }
    }
    return -1;
}

/* ---------- colors ---------- */
static int hexv(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
static const struct { const char *n; uint32_t c; } cnames[] = {
    {"black", 0x000000}, {"white", 0xFFFFFF}, {"red", 0xFF0000}, {"green", 0x008000}, {"blue", 0x0000FF},
    {"yellow", 0xFFFF00}, {"orange", 0xFFA500}, {"gray", 0x808080}, {"grey", 0x808080}, {"silver", 0xC0C0C0},
    {"purple", 0x800080}, {"pink", 0xFFC0CB}, {"brown", 0xA52A2A}, {"cyan", 0x00FFFF}, {"aqua", 0x00FFFF},
    {"magenta", 0xFF00FF}, {"fuchsia", 0xFF00FF}, {"lime", 0x00FF00}, {"navy", 0x000080}, {"teal", 0x008080},
    {"maroon", 0x800000}, {"olive", 0x808000}, {"gold", 0xFFD700}, {"darkgray", 0xA9A9A9}, {"lightgray", 0xD3D3D3},
    {0, 0}
};
/* returns 0 = none, 1 = color, 2 = unsupported paint (gradient) -> gray, -1 = unparsable */
static int parse_color(const char *s, int n, uint32_t *rgb) {
    while (n > 0 && is_ws(*s)) { s++; n--; }
    while (n > 0 && is_ws(s[n - 1])) n--;
    if (n <= 0) return -1;
    if (ci_eq(s, n, "none") || ci_eq(s, n, "transparent")) return 0;
    if (ci_eq(s, n, "currentcolor")) { *rgb = 0; return 1; }
    if (n >= 3 && w_nieq(s, "url", 3)) { *rgb = 0x808080; return 2; }
    if (s[0] == '#') {
        if (n == 4 || n == 5) { int r = hexv(s[1]), g = hexv(s[2]), b = hexv(s[3]); if (r < 0 || g < 0 || b < 0) return -1; *rgb = (uint32_t)((r * 17) << 16 | (g * 17) << 8 | (b * 17)); return 1; }
        if (n >= 7) { uint32_t v = 0; for (int i = 1; i < 7; i++) { int h = hexv(s[i]); if (h < 0) return -1; v = (v << 4) | (uint32_t)h; } *rgb = v; return 1; }
        return -1;
    }
    if (n > 4 && w_nieq(s, "rgb", 3)) {
        const char *p = s + 3, *e = s + n;
        if (p < e && (*p == 'a' || *p == 'A')) p++;
        if (p >= e || *p != '(') return -1;
        p++;
        double v[3];
        for (int i = 0; i < 3; i++) {
            p = num(p, e, &v[i]); if (!p) return -1;
            if (p < e && *p == '%') { v[i] = v[i] * 2.55; p++; }
            v[i] = d_max(0, d_min(255, v[i]));
        }
        *rgb = ((uint32_t)(v[0] + 0.5) << 16) | ((uint32_t)(v[1] + 0.5) << 8) | (uint32_t)(v[2] + 0.5);
        return 1;
    }
    for (int i = 0; cnames[i].n; i++) if (ci_eq(s, n, cnames[i].n)) { *rgb = cnames[i].c; return 1; }
    return -1;
}

/* ---------- style application ---------- */
static double parse_len(const char *s, int n, double def) {
    double v;
    const char *p = num(s, s + n, &v);
    return p ? v : def;
}

static void set_prop(gstate *g, const char *k, int kl, const char *v, int vl) {
    while (vl > 0 && is_ws(*v)) { v++; vl--; }
    while (vl > 0 && is_ws(v[vl - 1])) vl--;
    if (ci_eq(k, kl, "fill")) {
        uint32_t c; int r = parse_color(v, vl, &c);
        if (r == 0) g->fill_on = 0; else if (r > 0) { g->fill_on = 1; g->fill_rgb = c; }
    } else if (ci_eq(k, kl, "stroke")) {
        uint32_t c; int r = parse_color(v, vl, &c);
        if (r == 0) g->stroke_on = 0; else if (r > 0) { g->stroke_on = 1; g->stroke_rgb = c; }
    } else if (ci_eq(k, kl, "fill-opacity")) g->fop = d_max(0, d_min(1, parse_len(v, vl, 1)));
    else if (ci_eq(k, kl, "stroke-opacity")) g->sop = d_max(0, d_min(1, parse_len(v, vl, 1)));
    else if (ci_eq(k, kl, "opacity")) g->op *= d_max(0, d_min(1, parse_len(v, vl, 1)));
    else if (ci_eq(k, kl, "stroke-width")) g->sw = parse_len(v, vl, 1);
    else if (ci_eq(k, kl, "fill-rule")) g->evenodd = ci_eq(v, vl, "evenodd");
    else if (ci_eq(k, kl, "display")) { if (ci_eq(v, vl, "none")) g->hidden = 1; }
}

static void apply_decls(gstate *g, const char *s, int n) {
    const char *e = s + n;
    while (s < e) {
        while (s < e && (is_ws(*s) || *s == ';')) s++;
        const char *ks = s;
        while (s < e && *s != ':' && *s != ';') s++;
        if (s >= e || *s != ':') break;
        int kl = (int)(s - ks);
        while (kl > 0 && is_ws(ks[kl - 1])) kl--;
        s++;
        const char *vs = s;
        while (s < e && *s != ';') s++;
        set_prop(g, ks, kl, vs, (int)(s - vs));
    }
}

static void apply_transform(gstate *g, const char *s, int n) {
    const char *e = s + n;
    while (s < e) {
        while (s < e && (is_ws(*s))) s++;
        const char *ns = s;
        while (s < e && *s != '(' && !is_ws(*s)) s++;
        int nl = (int)(s - ns);
        while (s < e && *s != '(') s++;
        if (s >= e) break;
        s++;
        double a[6] = {0, 0, 0, 0, 0, 0}; int k = 0;
        for (;;) {
            const char *q = num(s, e, &a[k < 6 ? k : 5]);
            if (!q) break;
            if (k < 6) k++;
            s = q;
        }
        while (s < e && *s != ')') s++;
        if (s < e) s++;
        double t[6] = {1, 0, 0, 1, 0, 0};
        if (ci_eq(ns, nl, "matrix") && k >= 6) { for (int i = 0; i < 6; i++) t[i] = a[i]; }
        else if (ci_eq(ns, nl, "translate")) { t[4] = a[0]; t[5] = k > 1 ? a[1] : 0; }
        else if (ci_eq(ns, nl, "scale")) { t[0] = a[0]; t[3] = k > 1 ? a[1] : a[0]; }
        else if (ci_eq(ns, nl, "rotate")) {
            double r = a[0] * PI_ / 180, c = d_cos(r), sn = d_sin(r);
            t[0] = c; t[1] = sn; t[2] = -sn; t[3] = c;
            if (k >= 3) { t[4] = a[1] - (c * a[1] - sn * a[2]); t[5] = a[2] - (sn * a[1] + c * a[2]); }
        }
        else if (ci_eq(ns, nl, "skewx")) { double r = a[0] * PI_ / 180; t[2] = d_sin(r) / d_cos(r); }
        else if (ci_eq(ns, nl, "skewy")) { double r = a[0] * PI_ / 180; t[1] = d_sin(r) / d_cos(r); }
        else continue;
        double r6[6]; mat_mul(r6, g->m, t);
        for (int i = 0; i < 6; i++) g->m[i] = r6[i];
    }
}

static void apply_element_style(R *r, gstate *g, const char *ts, const char *te) {
    static const char *const pres[] = { "fill", "stroke", "fill-opacity", "stroke-opacity", "opacity", "stroke-width", "fill-rule", "display", 0 };
    const char *v; int l;
    for (int i = 0; pres[i]; i++) if ((l = attr(ts, te, pres[i], &v)) >= 0) set_prop(g, pres[i], (int)w_len(pres[i]), v, l);
    if ((l = attr(ts, te, "class", &v)) >= 0) {
        const char *p = v, *e = v + l;
        while (p < e) {
            while (p < e && is_ws(*p)) p++;
            const char *ws = p;
            while (p < e && !is_ws(*p)) p++;
            int wl = (int)(p - ws);
            for (int i = 0; i < r->ncls; i++) if (ci_eq(ws, wl, r->cls[i].name)) apply_decls(g, r->cls[i].decl, r->cls[i].dlen);
        }
    }
    if ((l = attr(ts, te, "style", &v)) >= 0) apply_decls(g, v, l);
    if ((l = attr(ts, te, "transform", &v)) >= 0) apply_transform(g, v, l);
}

/* parse simple ".a,.b{decl}" rules from a <style> body */
static void parse_css(R *r, const char *s, const char *e) {
    while (s < e) {
        while (s < e && *s != '.' && *s != '{') {
            if (*s == '/' && s + 1 < e && s[1] == '*') { s += 2; while (s + 1 < e && !(s[0] == '*' && s[1] == '/')) s++; s += 2; }
            else s++;
        }
        if (s >= e) break;
        const char *names[8]; int nl[8], nn = 0;
        while (s < e && *s != '{') {
            if (*s == '.') {
                s++; const char *ns = s;
                while (s < e && !is_ws(*s) && *s != ',' && *s != '{' && *s != '.' && *s != ':') s++;
                if (nn < 8) { names[nn] = ns; nl[nn++] = (int)(s - ns); }
            } else s++;
        }
        if (s >= e) break;
        s++;
        const char *ds = s;
        while (s < e && *s != '}') s++;
        for (int i = 0; i < nn && r->ncls < SVG_MAX_CLASS; i++) {
            cls_t *c = &r->cls[r->ncls++];
            int l = nl[i] < 23 ? nl[i] : 23;
            for (int k = 0; k < l; k++) c->name[k] = names[i][k];
            c->name[l] = 0; c->decl = ds; c->dlen = (int)(s - ds);
        }
        if (s < e) s++;
    }
}

/* ---------- path builder (device space points) ---------- */
static void p_begin(R *r) { r->npts = 0; r->nsub = 0; r->lastcmd = 0; }

static void p_point(R *r, const gstate *g, double x, double y) {
    if (r->npts >= SVG_MAX_PTS) return;
    double dx, dy; tx(g, x, y, &dx, &dy);
    r->pts[r->npts * 2] = dx; r->pts[r->npts * 2 + 1] = dy; r->npts++;
}
static void p_move(R *r, const gstate *g, double x, double y) {
    if (r->nsub >= SVG_MAX_SUB) return;
    r->sub_start[r->nsub] = r->npts; r->sub_closed[r->nsub] = 0; r->nsub++;
    p_point(r, g, x, y);
    r->cx = r->sx = x; r->cy = r->sy = y; r->lcx = x; r->lcy = y;
}
static void p_line(R *r, const gstate *g, double x, double y) {
    if (!r->nsub) p_move(r, g, r->cx, r->cy);
    p_point(r, g, x, y); r->cx = x; r->cy = y; r->lcx = x; r->lcy = y;
}
static void p_cubic(R *r, const gstate *g, double x1, double y1, double x2, double y2, double x3, double y3) {
    if (!r->nsub) p_move(r, g, r->cx, r->cy);
    double X[4], Y[4];
    tx(g, r->cx, r->cy, &X[0], &Y[0]); tx(g, x1, y1, &X[1], &Y[1]); tx(g, x2, y2, &X[2], &Y[2]); tx(g, x3, y3, &X[3], &Y[3]);
    double len = d_sqrt((X[1] - X[0]) * (X[1] - X[0]) + (Y[1] - Y[0]) * (Y[1] - Y[0])) +
                 d_sqrt((X[2] - X[1]) * (X[2] - X[1]) + (Y[2] - Y[1]) * (Y[2] - Y[1])) +
                 d_sqrt((X[3] - X[2]) * (X[3] - X[2]) + (Y[3] - Y[2]) * (Y[3] - Y[2]));
    int n = 3 + (int)(len / 3); if (n > 48) n = 48;
    for (int i = 1; i <= n; i++) {
        double t = (double)i / n, u = 1 - t;
        double b0 = u * u * u, b1 = 3 * u * u * t, b2 = 3 * u * t * t, b3 = t * t * t;
        if (r->npts >= SVG_MAX_PTS) break;
        r->pts[r->npts * 2] = b0 * X[0] + b1 * X[1] + b2 * X[2] + b3 * X[3];
        r->pts[r->npts * 2 + 1] = b0 * Y[0] + b1 * Y[1] + b2 * Y[2] + b3 * Y[3];
        r->npts++;
    }
    r->lcx = x2; r->lcy = y2; r->cx = x3; r->cy = y3;
}
static void p_close(R *r, const gstate *g) {
    (void)g;
    if (r->nsub) { r->sub_closed[r->nsub - 1] = 1; }
    r->cx = r->sx; r->cy = r->sy; r->lcx = r->cx; r->lcy = r->cy;
}
static void p_arc(R *r, const gstate *g, double rx, double ry, double phi_deg, int large, int sweep, double x2, double y2) {
    double x1 = r->cx, y1 = r->cy;
    rx = d_abs(rx); ry = d_abs(ry);
    if ((x1 == x2 && y1 == y2)) return;
    if (rx < 1e-9 || ry < 1e-9) { p_line(r, g, x2, y2); return; }
    double phi = phi_deg * PI_ / 180, cp = d_cos(phi), sp = d_sin(phi);
    double dx2 = (x1 - x2) / 2, dy2 = (y1 - y2) / 2;
    double x1p = cp * dx2 + sp * dy2, y1p = -sp * dx2 + cp * dy2;
    double lam = (x1p * x1p) / (rx * rx) + (y1p * y1p) / (ry * ry);
    if (lam > 1) { double s = d_sqrt(lam); rx *= s; ry *= s; }
    double num_ = rx * rx * ry * ry - rx * rx * y1p * y1p - ry * ry * x1p * x1p;
    double den = rx * rx * y1p * y1p + ry * ry * x1p * x1p;
    double co = den > 0 ? d_sqrt(d_max(0, num_ / den)) : 0;
    if (large == sweep) co = -co;
    double cxp = co * rx * y1p / ry, cyp = -co * ry * x1p / rx;
    double cx = cp * cxp - sp * cyp + (x1 + x2) / 2, cy = sp * cxp + cp * cyp + (y1 + y2) / 2;
    double th1 = d_atan2((y1p - cyp) / ry, (x1p - cxp) / rx);
    double th2 = d_atan2((-y1p - cyp) / ry, (-x1p - cxp) / rx);
    double dth = th2 - th1;
    if (!sweep && dth > 0) dth -= 2 * PI_;
    if (sweep && dth < 0) dth += 2 * PI_;
    int nseg = (int)(d_abs(dth) / (PI_ / 2) + 0.999); if (nseg < 1) nseg = 1;
    double delta = dth / nseg;
    double t = 4.0 / 3.0 * (d_sin(delta / 4) / d_cos(delta / 4));
    for (int i = 0; i < nseg; i++) {
        double a1 = th1 + i * delta, a2 = a1 + delta;
        double c1 = d_cos(a1), s1 = d_sin(a1), c2 = d_cos(a2), s2 = d_sin(a2);
        double ux[4] = { c1, c1 - t * s1, c2 + t * s2, c2 };
        double uy[4] = { s1, s1 + t * c1, s2 - t * c2, s2 };
        double X[4], Y[4];
        for (int k = 0; k < 4; k++) {
            X[k] = cx + rx * ux[k] * cp - ry * uy[k] * sp;
            Y[k] = cy + rx * ux[k] * sp + ry * uy[k] * cp;
        }
        if (i == nseg - 1) { X[3] = x2; Y[3] = y2; }
        p_cubic(r, g, X[1], Y[1], X[2], Y[2], X[3], Y[3]);
    }
    r->lcx = x2; r->lcy = y2; r->cx = x2; r->cy = y2;
}

/* ---------- coverage accumulation ---------- */
static void acc_line(R *r, double x0, double y0, double x1, double y1) {
    if (y0 == y1) return;
    double dir = 1;
    if (y0 > y1) { double t; t = x0; x0 = x1; x1 = t; t = y0; y0 = y1; y1 = t; dir = -1; }
    if (y1 <= 0 || y0 >= r->h) return;
    double dxdy = (x1 - x0) / (y1 - y0), x = x0;
    if (y0 < 0) { x -= y0 * dxdy; y0 = 0; }
    int ys = (int)y0;
    double yl = y1 > r->h ? r->h : y1;
    int ye = (int)yl; if ((double)ye < yl) ye++;
    int stride = r->w + 3;
    double W = r->w;
    for (int y = ys; y < ye; y++) {
        float *row = r->acc + y * stride;
        double ytop = (double)y > y0 ? (double)y : y0;
        double ybot = (double)(y + 1) < y1 ? (double)(y + 1) : y1;
        double dy = ybot - ytop;
        if (dy <= 0) continue;
        double xn = x + dxdy * dy, d = dy * dir;
        double a = x < xn ? x : xn, b = x < xn ? xn : x;
        x = xn;
        if (a < 0) a = 0; if (a > W) a = W;
        if (b < 0) b = 0; if (b > W) b = W;
        if (y < r->ymin) r->ymin = y;
        if (y > r->ymax) r->ymax = y;
        int x0i = (int)a; double x0f_ = a - x0i;
        int x1i = (int)b; if ((double)x1i < b) x1i++;
        if (x1i <= x0i + 1) {
            double xmf = 0.5 * (a + b) - x0i;
            row[x0i] += (float)(d - d * xmf);
            row[x0i + 1] += (float)(d * xmf);
        } else {
            double s = 1.0 / (b - a);
            double a0 = 0.5 * s * (1.0 - x0f_) * (1.0 - x0f_);
            double x1f = b - x1i + 1.0;
            double am = 0.5 * s * x1f * x1f;
            row[x0i] += (float)(d * a0);
            if (x1i == x0i + 2) {
                row[x0i + 1] += (float)(d * (1.0 - a0 - am));
            } else {
                double a1 = s * (1.5 - x0f_);
                row[x0i + 1] += (float)(d * (a1 - a0));
                for (int xi = x0i + 2; xi < x1i - 1; xi++) row[xi] += (float)(d * s);
                double a2 = a1 + (x1i - x0i - 3) * s;
                row[x1i - 1] += (float)(d * (1.0 - a2 - am));
            }
            row[x1i] += (float)(d * am);
        }
    }
}

static void acc_poly(R *r, const double *p, int n, int closed_always) {
    (void)closed_always;
    for (int i = 0; i + 1 < n; i++) acc_line(r, p[i * 2], p[i * 2 + 1], p[i * 2 + 2], p[i * 2 + 3]);
    if (n > 2) acc_line(r, p[(n - 1) * 2], p[(n - 1) * 2 + 1], p[0], p[1]);
}

static void flush_paint(R *r, uint32_t rgb, double alpha, int evenodd) {
    int stride = r->w + 3;
    if (r->ymax < r->ymin) return;
    for (int y = r->ymin; y <= r->ymax && y < r->h; y++) {
        float *row = r->acc + y * stride;
        double sum = 0;
        for (int x = 0; x < r->w; x++) {
            sum += row[x];
            double c = sum < 0 ? -sum : sum;
            if (evenodd) { while (c >= 2) c -= 2; if (c > 1) c = 2 - c; }
            else if (c > 1) c = 1;
            double A = c * alpha;
            if (A <= 0.002) continue;
            uint32_t d = r->px[y * r->w + x];
            double da = (d >> 24) / 255.0;
            double oa = A + da * (1 - A);
            double sr = (rgb >> 16) & 255, sg = (rgb >> 8) & 255, sb = rgb & 255;
            double dr = (d >> 16) & 255, dg = (d >> 8) & 255, db = d & 255;
            double k = da * (1 - A);
            uint32_t or_ = (uint32_t)((sr * A + dr * k) / oa + 0.5);
            uint32_t og = (uint32_t)((sg * A + dg * k) / oa + 0.5);
            uint32_t ob = (uint32_t)((sb * A + db * k) / oa + 0.5);
            uint32_t oA = (uint32_t)(oa * 255 + 0.5);
            if (or_ > 255) or_ = 255; if (og > 255) og = 255; if (ob > 255) ob = 255; if (oA > 255) oA = 255;
            r->px[y * r->w + x] = (oA << 24) | (or_ << 16) | (og << 8) | ob;
        }
        for (int x = 0; x < stride; x++) row[x] = 0;
    }
    r->ymin = r->h; r->ymax = -1;
}

static void stroke_poly(R *r, const double *p, int n, int closed, double hw) {
    int segs = closed ? n : n - 1;
    for (int i = 0; i < segs; i++) {
        double x0 = p[i * 2], y0 = p[i * 2 + 1];
        int j = (i + 1) % n;
        double x1 = p[j * 2], y1 = p[j * 2 + 1];
        double dx = x1 - x0, dy = y1 - y0, l = d_sqrt(dx * dx + dy * dy);
        if (l < 1e-6) continue;
        double nx = -dy / l * hw, ny = dx / l * hw;
        acc_line(r, x0 + nx, y0 + ny, x1 + nx, y1 + ny);
        acc_line(r, x1 + nx, y1 + ny, x1 - nx, y1 - ny);
        acc_line(r, x1 - nx, y1 - ny, x0 - nx, y0 - ny);
        acc_line(r, x0 - nx, y0 - ny, x0 + nx, y0 + ny);
    }
    /* round joins/caps: octagon at every vertex (same orientation as the quads) */
    static const double oc[8] = { 1.0, 0.7071067811865476, 0.0, -0.7071067811865476, -1.0, -0.7071067811865476, 0.0, 0.7071067811865476 };
    static const double os[8] = { 0.0, -0.7071067811865476, -1.0, -0.7071067811865476, 0.0, 0.7071067811865476, 1.0, 0.7071067811865476 };
    for (int i = 0; i < n; i++) {
        double cx = p[i * 2], cy = p[i * 2 + 1];
        for (int k = 0; k < 8; k++) {
            int k2 = (k + 1) & 7;
            acc_line(r, cx + hw * oc[k], cy + hw * os[k], cx + hw * oc[k2], cy + hw * os[k2]);
        }
    }
}

static void draw_path(R *r, const gstate *g) {
    if (g->hidden) return;
    if (g->fill_on && g->fop * g->op > 0) {
        for (int s = 0; s < r->nsub; s++) {
            int a = r->sub_start[s], b = (s + 1 < r->nsub) ? r->sub_start[s + 1] : r->npts;
            if (b - a >= 3) acc_poly(r, r->pts + a * 2, b - a, 1);
        }
        flush_paint(r, g->fill_rgb, g->fop * g->op, g->evenodd);
    }
    if (g->stroke_on && g->sop * g->op > 0 && g->sw > 0) {
        double sc = d_sqrt(d_abs(g->m[0] * g->m[3] - g->m[1] * g->m[2]));
        double hw = g->sw * sc / 2; if (hw < 0.5) hw = 0.5;
        for (int s = 0; s < r->nsub; s++) {
            int a = r->sub_start[s], b = (s + 1 < r->nsub) ? r->sub_start[s + 1] : r->npts;
            if (b - a >= 1) stroke_poly(r, r->pts + a * 2, b - a, r->sub_closed[s], hw);
        }
        flush_paint(r, g->stroke_rgb, g->sop * g->op, 0);
    }
}

/* ---------- path data ---------- */
static void do_path_data(R *r, const gstate *g, const char *s, int n) {
    const char *p = s, *e = s + n;
    int cmd = 0;
    double a[7];
    p_begin(r);
    r->cx = r->cy = r->sx = r->sy = 0;
    int prev = 0;   /* previous command, for S/T reflection */
    while (p < e) {
        while (p < e && is_ws(*p)) p++;
        if (p >= e) break;
        if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z')) { cmd = *p++; }
        else if (!cmd) break;
        int uc = cmd >= 'a' ? cmd - 32 : cmd, rel = cmd >= 'a';
        int need = uc == 'M' || uc == 'L' || uc == 'T' ? 2 : uc == 'H' || uc == 'V' ? 1 : uc == 'C' ? 6 : uc == 'S' || uc == 'Q' ? 4 : uc == 'A' ? 7 : 0;
        if (uc == 'Z') {
            p_close(r, g); prev = 'Z';
            continue;
        }
        if (!need) break;
        int ok = 1;
        for (int i = 0; i < need; i++) {
            if (uc == 'A' && (i == 3 || i == 4)) {   /* flags may be glued: "01.5" */
                while (p < e && is_ws(*p)) p++;
                if (p >= e || (*p != '0' && *p != '1')) { ok = 0; break; }
                a[i] = *p - '0'; p++;
            } else {
                const char *q = num(p, e, &a[i]);
                if (!q) { ok = 0; break; }
                p = q;
            }
        }
        if (!ok) break;
        double ox = rel ? r->cx : 0, oy = rel ? r->cy : 0;
        switch (uc) {
        case 'M': p_move(r, g, a[0] + ox, a[1] + oy); cmd = rel ? 'l' : 'L'; break;
        case 'L': p_line(r, g, a[0] + ox, a[1] + oy); break;
        case 'H': p_line(r, g, a[0] + ox, r->cy); break;
        case 'V': p_line(r, g, r->cx, a[0] + oy); break;
        case 'C': p_cubic(r, g, a[0] + ox, a[1] + oy, a[2] + ox, a[3] + oy, a[4] + ox, a[5] + oy); break;
        case 'S': {
            double c1x = r->cx, c1y = r->cy;
            if (prev == 'C' || prev == 'S') { c1x = 2 * r->cx - r->lcx; c1y = 2 * r->cy - r->lcy; }
            p_cubic(r, g, c1x, c1y, a[0] + ox, a[1] + oy, a[2] + ox, a[3] + oy);
            break;
        }
        case 'Q': {
            double qx = a[0] + ox, qy = a[1] + oy, x3 = a[2] + ox, y3 = a[3] + oy, x0 = r->cx, y0 = r->cy;
            p_cubic(r, g, x0 + 2.0 / 3 * (qx - x0), y0 + 2.0 / 3 * (qy - y0), x3 + 2.0 / 3 * (qx - x3), y3 + 2.0 / 3 * (qy - y3), x3, y3);
            r->lcx = qx; r->lcy = qy;
            break;
        }
        case 'T': {
            double qx = r->cx, qy = r->cy;
            if (prev == 'Q' || prev == 'T') { qx = 2 * r->cx - r->lcx; qy = 2 * r->cy - r->lcy; }
            double x3 = a[0] + ox, y3 = a[1] + oy, x0 = r->cx, y0 = r->cy;
            p_cubic(r, g, x0 + 2.0 / 3 * (qx - x0), y0 + 2.0 / 3 * (qy - y0), x3 + 2.0 / 3 * (qx - x3), y3 + 2.0 / 3 * (qy - y3), x3, y3);
            r->lcx = qx; r->lcy = qy;
            break;
        }
        case 'A': p_arc(r, g, a[0], a[1], a[2], (int)a[3], (int)a[4], a[5] + ox, a[6] + oy); break;
        }
        prev = uc;
    }
}

static void shape_rect(R *r, const gstate *g, double x, double y, double w, double h, double rx, double ry) {
    p_begin(r);
    if (rx <= 0 && ry <= 0) {
        p_move(r, g, x, y); p_line(r, g, x + w, y); p_line(r, g, x + w, y + h); p_line(r, g, x, y + h); p_close(r, g);
        return;
    }
    if (rx <= 0) rx = ry; if (ry <= 0) ry = rx;
    if (rx > w / 2) rx = w / 2; if (ry > h / 2) ry = h / 2;
    p_move(r, g, x + rx, y);
    p_line(r, g, x + w - rx, y);   p_arc(r, g, rx, ry, 0, 0, 1, x + w, y + ry);
    p_line(r, g, x + w, y + h - ry); p_arc(r, g, rx, ry, 0, 0, 1, x + w - rx, y + h);
    p_line(r, g, x + rx, y + h);   p_arc(r, g, rx, ry, 0, 0, 1, x, y + h - ry);
    p_line(r, g, x, y + ry);       p_arc(r, g, rx, ry, 0, 0, 1, x + rx, y);
    p_close(r, g);
}
static void shape_ellipse(R *r, const gstate *g, double cx, double cy, double rx, double ry) {
    p_begin(r);
    if (rx <= 0 || ry <= 0) return;
    p_move(r, g, cx + rx, cy);
    p_arc(r, g, rx, ry, 0, 0, 1, cx, cy + ry);
    p_arc(r, g, rx, ry, 0, 0, 1, cx - rx, cy);
    p_arc(r, g, rx, ry, 0, 0, 1, cx, cy - ry);
    p_arc(r, g, rx, ry, 0, 0, 1, cx + rx, cy);
    p_close(r, g);
}
static void shape_poly(R *r, const gstate *g, const char *s, int n, int closed) {
    const char *p = s, *e = s + n; double x, y; int first = 1;
    p_begin(r);
    for (;;) {
        const char *q = num(p, e, &x); if (!q) break;
        const char *q2 = num(q, e, &y); if (!q2) break;
        p = q2;
        if (first) { p_move(r, g, x, y); first = 0; } else p_line(r, g, x, y);
    }
    if (closed && !first) p_close(r, g);
}

static double dattr(const char *ts, const char *te, const char *name, double def) {
    const char *v; int l = attr(ts, te, name, &v);
    return l >= 0 ? parse_len(v, l, def) : def;
}

/* ---------- main entry ---------- */
static int name_is(const char *s, int n, const char *name) { return ci_eq(s, n, name); }

uint32_t *svg_render(const char *src, int len, int *ow, int *oh)
{
    int req_w = ow ? *ow : 0, req_h = oh ? *oh : 0;
    const char *end = src + len;
    /* find <svg ...> */
    const char *p = src, *svs = 0, *sve = 0;
    while (p < end) {
        if (*p == '<' && p + 4 < end && w_nieq(p + 1, "svg", 3) && (is_ws(p[4]) || p[4] == '>' || p[4] == '/')) {
            svs = p;
            const char *q = p; char qc = 0;
            while (q < end && (qc || *q != '>')) { if (qc) { if (*q == qc) qc = 0; } else if (*q == '"' || *q == '\'') qc = *q; q++; }
            sve = q; break;
        }
        p++;
    }
    if (!svs || !sve) return 0;

    double vbx = 0, vby = 0, vbw = 0, vbh = 0;
    const char *v; int l;
    if ((l = attr(svs, sve, "viewBox", &v)) >= 0) {
        const char *q = v, *e = v + l;
        q = num(q, e, &vbx); if (q) q = num(q, e, &vby); if (q) q = num(q, e, &vbw); if (q) q = num(q, e, &vbh);
        if (!q) vbw = vbh = 0;
    }
    double aw = dattr(svs, sve, "width", 0), ah = dattr(svs, sve, "height", 0);
    if ((l = attr(svs, sve, "width", &v)) >= 0 && l > 0 && v[l - 1] == '%') aw = 0;
    if ((l = attr(svs, sve, "height", &v)) >= 0 && l > 0 && v[l - 1] == '%') ah = 0;
    if (aw <= 0 && ah <= 0 && vbw > 0) { aw = vbw; ah = vbh; }
    else if (aw <= 0 && ah > 0) aw = vbw > 0 ? ah * vbw / vbh : ah;
    else if (ah <= 0 && aw > 0) ah = vbw > 0 ? aw * vbh / vbw : aw;
    if (aw <= 0 || ah <= 0) { aw = 300; ah = 150; }
    if (vbw <= 0 || vbh <= 0) { vbx = vby = 0; vbw = aw; vbh = ah; }

    double fw = aw, fh = ah;
    if (req_w > 0 && req_h > 0) { fw = req_w; fh = req_h; }
    else if (req_w > 0) { fw = req_w; fh = req_w * ah / aw; }
    else if (req_h > 0) { fh = req_h; fw = req_h * aw / ah; }
    double big = fw > fh ? fw : fh;
    if (big > SVG_MAX_SIDE) { fw = fw * SVG_MAX_SIDE / big; fh = fh * SVG_MAX_SIDE / big; }
    int W = (int)(fw + 0.5), H = (int)(fh + 0.5);
    if (W < 1) W = 1; if (H < 1) H = 1;

    R *r = (R *)web_raw_alloc(sizeof(R));
    if (!r) return 0;
    for (unsigned i = 0; i < sizeof(R); i++) ((uint8_t *)r)[i] = 0;
    r->w = W; r->h = H;
    r->px = (uint32_t *)web_raw_alloc((uint32_t)W * (uint32_t)H * 4u);
    r->acc = (float *)web_raw_alloc((uint32_t)(W + 3) * (uint32_t)H * 4u);
    r->pts = (double *)web_raw_alloc((uint32_t)SVG_MAX_PTS * 16u);
    if (!r->px || !r->acc || !r->pts) {
        if (r->px) web_raw_free(r->px);
        if (r->acc) web_raw_free(r->acc);
        if (r->pts) web_raw_free(r->pts);
        web_raw_free(r); return 0;
    }
    for (int i = 0; i < W * H; i++) r->px[i] = 0;
    for (int i = 0; i < (W + 3) * H; i++) r->acc[i] = 0;
    r->ymin = H; r->ymax = -1;

    /* viewBox -> pixels (xMidYMid meet) */
    double sx = W / vbw, sy = H / vbh, sc = sx < sy ? sx : sy;
    gstate *g0 = &r->st[0];
    g0->m[0] = sc; g0->m[1] = 0; g0->m[2] = 0; g0->m[3] = sc;
    g0->m[4] = (W - vbw * sc) / 2 - vbx * sc; g0->m[5] = (H - vbh * sc) / 2 - vby * sc;
    g0->fill_on = 1; g0->fill_rgb = 0; g0->fop = 1; g0->sop = 1; g0->op = 1; g0->sw = 1;
    r->sp = 0;
    apply_element_style(r, g0, svs, sve);   /* fill etc. on <svg> itself (transform attr is ignored below) */
    g0->m[0] = sc; g0->m[1] = 0; g0->m[2] = 0; g0->m[3] = sc;
    g0->m[4] = (W - vbw * sc) / 2 - vbx * sc; g0->m[5] = (H - vbh * sc) / 2 - vby * sc;

    int skip = 0;
    p = sve + 1;
    while (p < end) {
        while (p < end && *p != '<') p++;
        if (p >= end) break;
        if (p + 3 < end && p[1] == '!' && p[2] == '-' && p[3] == '-') {
            p += 4; while (p + 2 < end && !(p[0] == '-' && p[1] == '-' && p[2] == '>')) p++;
            p += 3; continue;
        }
        if (p + 1 < end && (p[1] == '?' || p[1] == '!')) {
            const char *q = p; while (q < end && *q != '>') q++;
            p = q + 1; continue;
        }
        int closing = p + 1 < end && p[1] == '/';
        const char *ns = p + 1 + (closing ? 1 : 0);
        const char *q = ns;
        while (q < end && !is_ws(*q) && *q != '>' && *q != '/') q++;
        int nl = (int)(q - ns);
        const char *te = q; char qc = 0;
        while (te < end && (qc || *te != '>')) { if (qc) { if (*te == qc) qc = 0; } else if (*te == '"' || *te == '\'') qc = *te; te++; }
        int selfclose = te > p && te[-1] == '/';
        const char *next = te < end ? te + 1 : end;

        if (skip > 0) {
            if (closing) skip--; else if (!selfclose) skip++;
            p = next; continue;
        }
        if (closing) {
            if (name_is(ns, nl, "svg")) break;
            if (r->sp > 0) r->sp--;
            p = next; continue;
        }
        if (name_is(ns, nl, "style")) {
            const char *cs = next, *ce = cs;
            while (ce < end && !(ce[0] == '<' && ce + 1 < end && ce[1] == '/')) ce++;
            parse_css(r, cs, ce);
            while (ce < end && *ce != '>') ce++;
            p = ce < end ? ce + 1 : end; continue;
        }
        if (name_is(ns, nl, "defs") || name_is(ns, nl, "clippath") || name_is(ns, nl, "mask") || name_is(ns, nl, "symbol") ||
            name_is(ns, nl, "title") || name_is(ns, nl, "desc") || name_is(ns, nl, "metadata") || name_is(ns, nl, "lineargradient") ||
            name_is(ns, nl, "radialgradient") || name_is(ns, nl, "pattern") || name_is(ns, nl, "filter") || name_is(ns, nl, "marker") ||
            name_is(ns, nl, "text") || name_is(ns, nl, "script") || name_is(ns, nl, "foreignobject")) {
            if (!selfclose) skip = 1;
            p = next; continue;
        }

        gstate g = r->st[r->sp];
        apply_element_style(r, &g, ns, te);
        int shape = 1;
        if (name_is(ns, nl, "path")) {
            if ((l = attr(ns, te, "d", &v)) >= 0) { do_path_data(r, &g, v, l); draw_path(r, &g); }
        } else if (name_is(ns, nl, "rect")) {
            shape_rect(r, &g, dattr(ns, te, "x", 0), dattr(ns, te, "y", 0), dattr(ns, te, "width", 0), dattr(ns, te, "height", 0),
                       dattr(ns, te, "rx", 0), dattr(ns, te, "ry", 0));
            if (dattr(ns, te, "width", 0) > 0 && dattr(ns, te, "height", 0) > 0) draw_path(r, &g);
        } else if (name_is(ns, nl, "circle")) {
            double rr = dattr(ns, te, "r", 0);
            shape_ellipse(r, &g, dattr(ns, te, "cx", 0), dattr(ns, te, "cy", 0), rr, rr); draw_path(r, &g);
        } else if (name_is(ns, nl, "ellipse")) {
            shape_ellipse(r, &g, dattr(ns, te, "cx", 0), dattr(ns, te, "cy", 0), dattr(ns, te, "rx", 0), dattr(ns, te, "ry", 0)); draw_path(r, &g);
        } else if (name_is(ns, nl, "line")) {
            p_begin(r);
            p_move(r, &g, dattr(ns, te, "x1", 0), dattr(ns, te, "y1", 0));
            p_line(r, &g, dattr(ns, te, "x2", 0), dattr(ns, te, "y2", 0));
            g.fill_on = 0; draw_path(r, &g);
        } else if (name_is(ns, nl, "polygon") || name_is(ns, nl, "polyline")) {
            if ((l = attr(ns, te, "points", &v)) >= 0) { shape_poly(r, &g, v, l, name_is(ns, nl, "polygon")); draw_path(r, &g); }
        } else shape = 0;

        if (!shape || !selfclose) {
            /* container (g, a, nested svg, unknown) or a non-self-closed shape: push state */
            if (!selfclose) {
                if (r->sp + 1 < SVG_STACK) { r->st[r->sp + 1] = g; r->sp++; }
                else skip = 0;
            }
        }
        p = next;
    }

    web_raw_free(r->acc);
    web_raw_free(r->pts);
    uint32_t *out = r->px;
    web_raw_free(r);
    *ow = W; *oh = H;
    return out;
}