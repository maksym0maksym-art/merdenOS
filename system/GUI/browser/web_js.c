
#include "web.h"

void web_fpu_init(void) __attribute__((weak));

#define JS_STEP_LIMIT   3000000
#define JS_MAX_DEPTH    36

enum { JT_UNDEF = 0, JT_NULL, JT_BOOL, JT_NUM, JT_STR, JT_OBJ, JT_FLT };

typedef struct jsobj jsobj;
typedef struct { uint8_t t; union { int32_t n; const char *s; jsobj *o; double d; } u; } jsval;

typedef struct jsprop { const char *name; jsval v; struct jsprop *next; uint8_t acc; } jsprop;

enum { OC_PLAIN = 1, OC_ARRAY, OC_FUNC, OC_NATIVE, OC_DOM, OC_DOC, OC_WINDOW, OC_STYLE, OC_CLASSLIST,
       OC_DATASET, OC_ERROR, OC_STORAGE, OC_LOCATION, OC_EVENT };

struct jn;
struct jscope;

struct jsobj {
    uint8_t         cls;
    uint8_t         arrow;
    int16_t         nat;
    jsprop         *props;
    jsval          *arr;
    int             len, cap;
    struct jn      *fn;
    struct jscope  *scope;
    jsval           bthis;
    wnode          *node;
    struct jsobj   *ctor;
    struct jsobj   *proto;
    struct jsobj   *prototype;
    struct jsobj   *parent;
    struct jsobj   *home;
    struct jn      *cdef;
    jsprop         *accs;
    uint8_t         is_static;
};

typedef struct jsvar { const char *name; jsval v; struct jsvar *next; } jsvar;
typedef struct jscope { jsvar *vars; struct jscope *parent; int is_func; jsval this_; struct jsobj *fobj; } jscope;

typedef struct jsrt {
    wpage   *pg;
    jscope  *global;
    jsobj   *window, *document, *location, *storage;
    jsval    exc;
    int      has_exc;
    int      depth;
    int      steps;
    int      prevented, stopped;
    jsval    retval;
    jsobj   *nat_objs[256];
    wlistener *doc_listeners, *win_listeners;
    jsobj *micro[128];
    unsigned micro_head, micro_len;
    int draining, ready;
    int      cookie_set;
    char    *cookie;
    uint32_t rng;
} jsrt;

#define UNDEF ((jsval){JT_UNDEF, {0}})
static jsval mk_num(int32_t n) { jsval v; v.t = JT_NUM; v.u.n = n; return v; }
static jsval mk_bool(int b) { jsval v; v.t = JT_BOOL; v.u.n = b ? 1 : 0; return v; }
static jsval mk_str(const char *s) { jsval v; v.t = JT_STR; v.u.s = s; return v; }
static jsval mk_obj(jsobj *o) { jsval v; v.t = JT_OBJ; v.u.o = o; return v; }
static jsval mk_null(void) { jsval v; v.t = JT_NULL; v.u.n = 0; return v; }


#define IS_NUM(v) ((v).t == JT_NUM || (v).t == JT_FLT)

static double d_nan(void) { return __builtin_nan(""); }
static double d_inf(void) { return __builtin_inf(); }
static int d_isnan(double d) { return d != d; }
static int d_isinf(double d) { return d == __builtin_inf() || d == -__builtin_inf(); }

static jsval mk_dbl(double d) {
    if (d >= -2147483648.0 && d <= 2147483647.0) {
        int32_t i = (int32_t)d;
        if ((double)i == d && !(i == 0 && (1.0 / d) < 0)) return mk_num(i);
    }
    jsval v; v.t = JT_FLT; v.u.d = d; return v;
}

static double d_trunc(double x) {
    if (!(x > -4.0e15 && x < 4.0e15)) return x;
    return (double)(long long)x;
}
static double d_floor(double x) { double t = d_trunc(x); return (t > x) ? t - 1.0 : t; }
static double d_ceil(double x)  { double t = d_trunc(x); return (t < x) ? t + 1.0 : t; }
static double d_round(double x) { return d_floor(x + 0.5); }

static double d_fmod(double a, double b) {
    if (b == 0 || d_isnan(a) || d_isnan(b) || d_isinf(a)) return d_nan();
    if (d_isinf(b)) return a;
    long double r = (long double)a, m = (long double)b;
    __asm__("1:\n\tfprem\n\tfnstsw %%ax\n\ttestb $4, %%ah\n\tjnz 1b" : "+t"(r) : "u"(m) : "ax", "cc");
    return (double)r;
}

static int32_t d_to_i32(double d) {
    if (d != d || d_isinf(d)) return 0;
    if (d >= -2147483648.0 && d <= 2147483647.0) return (int32_t)d;
    double m = d_fmod(d_trunc(d), 4294967296.0);
    if (m < 0) m += 4294967296.0;
    return (int32_t)(uint32_t)(long long)m;
}

static long double d_p10(int e) {
    long double r = 1.0L, b = 10.0L;
    if (e < 0) e = -e;
    while (e) { if (e & 1) r *= b; b *= b; e >>= 1; }
    return r;
}

static double d_sqrt(double x) { if (x < 0) return d_nan(); double r; __asm__("fsqrt" : "=t"(r) : "0"(x)); return r; }
static long double ld_ln(long double x) {
    long double r;
    __asm__("fldln2\n\tfxch\n\tfyl2x" : "=t"(r) : "0"(x) : "st(1)");
    return r;
}
static double d_ln(double x) {
    if (x < 0 || d_isnan(x)) return d_nan();
    if (x == 0) return -d_inf();
    return (double)ld_ln((long double)x);
}
static double d_sin(double x) { double r; __asm__("fsin" : "=t"(r) : "0"(x)); return r; }
static double d_cos(double x) { double r; __asm__("fcos" : "=t"(r) : "0"(x)); return r; }
static double d_atan2(double y, double x) { double r; __asm__("fpatan" : "=t"(r) : "0"(x), "u"(y) : "st(1)"); return r; }

static long double ld_exp(long double x) {
    const long double LN2 = 0.693147180559945309417232121458L;
    long double kf = (long double)(long long)(x / LN2 + (x >= 0 ? 0.5L : -0.5L));
    long double r = x - kf * LN2;
    long double term = 1.0L, sum = 1.0L;
    for (int i = 1; i < 28; i++) { term = term * r / (long double)i; sum += term; }
    int k = (int)kf;
    while (k > 0) { sum *= 2.0L; k--; }
    while (k < 0) { sum *= 0.5L; k++; }
    return sum;
}
static double d_exp(double x) {
    if (d_isnan(x)) return x;
    if (x > 709.78) return d_inf();
    if (x < -745.0) return 0.0;
    return (double)ld_exp((long double)x);
}

static double d_pow(double x, double y) {
    if (y == 0) return 1.0;
    if (d_isnan(x) || d_isnan(y)) return d_nan();
    if (y == d_trunc(y) && y > -2048 && y < 2048) {
        long double r = 1.0L, b = (long double)x;
        int n = (int)(y < 0 ? -y : y);
        while (n) { if (n & 1) r *= b; b *= b; n >>= 1; }
        return (double)(y < 0 ? 1.0L / r : r);
    }
    if (x == 0) return y > 0 ? 0.0 : d_inf();
    if (x < 0) return d_nan();
    long double e = (long double)y * ld_ln((long double)x);
    if (e > 709.78L) return d_inf();
    if (e < -745.0L) return 0.0;
    return (double)ld_exp(e);
}

static double parse_dbl(const char *s, int *used) {
    int i = 0, neg = 0;
    while (w_isspace(s[i])) i++;
    if (s[i] == '-' || s[i] == '+') { neg = s[i] == '-'; i++; }
    if (w_neq(s + i, "Infinity", 8)) { if (used) *used = i + 8; return neg ? -d_inf() : d_inf(); }
    long double m = 0;
    int any = 0, dexp = 0, sig = 0;
    while (w_isdigit(s[i])) { any = 1; if (sig < 19) { m = m * 10 + (s[i] - '0'); if (m > 0) sig++; } else dexp++; i++; }
    if (s[i] == '.') {
        i++;
        while (w_isdigit(s[i])) { any = 1; if (sig < 19) { m = m * 10 + (s[i] - '0'); if (m > 0) sig++; dexp--; } i++; }
    }
    if (!any) { if (used) *used = 0; return d_nan(); }
    if ((s[i] == 'e' || s[i] == 'E') && (w_isdigit(s[i + 1]) || ((s[i + 1] == '+' || s[i + 1] == '-') && w_isdigit(s[i + 2])))) {
        i++;
        int eneg = 0, e = 0;
        if (s[i] == '+') i++; else if (s[i] == '-') { eneg = 1; i++; }
        while (w_isdigit(s[i])) { if (e < 10000) e = e * 10 + (s[i] - '0'); i++; }
        dexp += eneg ? -e : e;
    }
    long double r = m;
    if (dexp > 0)      { if (dexp > 400) r = d_inf(); else r *= d_p10(dexp); }
    else if (dexp < 0) { if (dexp < -400) r = 0; else r /= d_p10(dexp); }
    if (used) *used = i;
    return neg ? -(double)r : (double)r;
}

static double str_to_dbl_full(const char *s) {
    int i = 0;
    while (w_isspace(s[i])) i++;
    if (!s[i]) return 0.0;
    if (s[i] == '0' && (s[i + 1] == 'x' || s[i + 1] == 'X')) {
        double v = 0; i += 2; int any = 0;
        for (;; i++) {
            int h = s[i], d;
            if (h >= '0' && h <= '9') d = h - '0'; else if (h >= 'a' && h <= 'f') d = h - 'a' + 10; else if (h >= 'A' && h <= 'F') d = h - 'A' + 10; else break;
            v = v * 16 + d; any = 1;
        }
        while (w_isspace(s[i])) i++;
        return (any && !s[i]) ? v : d_nan();
    }
    int used = 0;
    double v = parse_dbl(s, &used);
    if (!used) return d_nan();
    i = used;
    while (w_isspace(s[i])) i++;
    return s[i] ? d_nan() : v;
}

static double to_dbl(jsval v) {
    switch (v.t) {
    case JT_UNDEF: return d_nan();
    case JT_NULL: return 0.0;
    case JT_BOOL: case JT_NUM: return (double)v.u.n;
    case JT_FLT: return v.u.d;
    case JT_STR: return str_to_dbl_full(v.u.s);
    default: return d_nan();
    }
}

#define RT(pg) ((jsrt *)(pg)->rt)
#define JA(rt, n) wa_alloc(&(rt)->pg->js, (n))

static void dirty(jsrt *rt) { rt->pg->need_style = 1; rt->pg->need_layout = 1; rt->pg->changed = 1; }

static jsobj *new_obj(jsrt *rt, int cls) {
    jsobj *o = (jsobj *)JA(rt, sizeof(jsobj));
    if (o) o->cls = (uint8_t)cls;
    return o;
}

static jsprop *find_prop(jsobj *o, const char *name) {
    for (jsprop *p = o->props; p; p = p->next) if (w_eq(p->name, name)) return p;
    return 0;
}

static jsprop *find_acc(jsobj *o, const char *name, int kind);
static void put_prop(jsrt *rt, jsobj *o, const char *name, jsval v) {
    if (name[0] == '#') {
        jsprop *q = find_acc(o, name, 3);
        if (q) { q->v = v; return; }
        q = (jsprop *)JA(rt, sizeof(jsprop));
        if (!q) return;
        q->name = wa_dup(&rt->pg->js, name, -1); q->v = v; q->acc = 3;
        jsprop **qq = &o->accs;
        while (*qq) qq = &(*qq)->next;
        *qq = q;
        return;
    }
    jsprop *p = find_prop(o, name);
    if (p) { p->v = v; return; }
    p = (jsprop *)JA(rt, sizeof(jsprop));
    if (!p) return;
    p->name = wa_dup(&rt->pg->js, name, -1);
    p->v = v;
    jsprop **pp = &o->props;
    while (*pp) pp = &(*pp)->next;
    *pp = p;
}

static jsprop *find_acc(jsobj *o, const char *name, int kind) {
    for (jsprop *p = o->accs; p; p = p->next) if (p->acc == kind && w_eq(p->name, name)) return p;
    return 0;
}
static void put_accessor(jsrt *rt, jsobj *o, const char *name, jsval fn, int kind) {
    jsprop *p = find_acc(o, name, kind);
    if (p) { p->v = fn; return; }
    p = (jsprop *)JA(rt, sizeof(jsprop));
    if (!p) return;
    p->name = wa_dup(&rt->pg->js, name, -1);
    p->v = fn; p->acc = (uint8_t)kind;
    jsprop **pp = &o->accs;
    while (*pp) pp = &(*pp)->next;
    *pp = p;
}

static jsval throw_err(jsrt *rt, const char *name, const char *msg) {
    jsobj *e = new_obj(rt, OC_ERROR);
    if (e) {
        put_prop(rt, e, "name", mk_str(name));
        put_prop(rt, e, "message", mk_str(wa_dup(&rt->pg->js, msg, -1)));
    }
    rt->exc = e ? mk_obj(e) : mk_str(msg);
    rt->has_exc = 1;
    return UNDEF;
}

static const char *dup_n(jsrt *rt, const char *s, int n) {
    char *d = wa_dup(&rt->pg->js, s, n);
    return d ? d : "";
}

static const char *num_str(jsrt *rt, int32_t n) {
    char t[16]; int l = w_itoa(n, t);
    return dup_n(rt, t, l);
}

static long long dig_round(double a, int P, int *e10) {
    int e = (int)d_floor(d_ln(a) / 2.302585092994046);
    long double x = (long double)a;
    long double sc = (e >= 0) ? x / d_p10(e) : x * d_p10(e);
    if (sc >= 10.0L) e++; else if (sc < 1.0L) e--;
    int k = P - 1 - e;
    long double v = (k >= 0) ? x * d_p10(k) : x / d_p10(k);
    long long N = (long long)(v + 0.5L);
    long long lim = 1;
    for (int i = 1; i < P; i++) lim *= 10;
    if (N >= lim * 10) { N = lim; e++; }
    *e10 = e;
    return N;
}

static int ll_digits(long long N, char *out) {
    long double ld = (long double)N;
    int32_t hi = (int32_t)(ld / 1000000000.0L);
    int32_t lo = (int32_t)(ld - (long double)hi * 1000000000.0L);
    char t[24]; int n = 0, o = 0;
    if (hi > 0) { int h = hi; while (h) { t[n++] = (char)('0' + h % 10); h /= 10; } while (n) out[o++] = t[--n]; }
    for (int i = 8; i >= 0; i--) { int d = lo; for (int k = 0; k < i; k++) d /= 10; if (hi > 0 || o > 0 || d > 0 || i == 0) out[o++] = (char)('0' + d % 10); }
    out[o] = 0;
    return o;
}

static const char *dbl_str(jsrt *rt, double d) {
    if (d != d) return "NaN";
    if (d_isinf(d)) return d > 0 ? "Infinity" : "-Infinity";
    if (d == 0) return "0";
    char out[64]; int o = 0;
    double a = d < 0 ? -d : d;
    if (d < 0) out[o++] = '-';

    char dg[32]; int e = 0, k = 0;
    for (int P = 1; P <= 17; P++) {
        long long N = dig_round(a, P, &e);
        long double back = (long double)N;
        int ex = e - P + 1;
        back = (ex >= 0) ? back * d_p10(ex) : back / d_p10(ex);
        if ((double)back == a || P == 17) { k = ll_digits(N, dg); break; }
    }
    while (k > 1 && dg[k - 1] == '0') k--;
    int n = e + 1;
    if (k <= n && n <= 21) { for (int i = 0; i < k; i++) out[o++] = dg[i]; for (int i = k; i < n; i++) out[o++] = '0'; }
    else if (n > 0 && n <= 21) { for (int i = 0; i < n; i++) out[o++] = dg[i]; out[o++] = '.'; for (int i = n; i < k; i++) out[o++] = dg[i]; }
    else if (n > -6 && n <= 0) { out[o++] = '0'; out[o++] = '.'; for (int i = 0; i < -n; i++) out[o++] = '0'; for (int i = 0; i < k; i++) out[o++] = dg[i]; }
    else {
        out[o++] = dg[0];
        if (k > 1) { out[o++] = '.'; for (int i = 1; i < k; i++) out[o++] = dg[i]; }
        out[o++] = 'e'; out[o++] = (n - 1) >= 0 ? '+' : '-';
        int ee = n - 1 < 0 ? -(n - 1) : n - 1; char t[8]; int tn = 0;
        while (ee) { t[tn++] = (char)('0' + ee % 10); ee /= 10; }
        if (!tn) t[tn++] = '0';
        while (tn) out[o++] = t[--tn];
    }
    return dup_n(rt, out, o);
}

static const char *dbl_fixed(jsrt *rt, double v, int digits) {
    if (v != v) return "NaN";
    if (d_isinf(v)) return v > 0 ? "Infinity" : "-Infinity";
    int neg = v < 0;
    double a = neg ? -v : v;
    long double sc = (long double)a * d_p10(digits);
    if (sc > 2.0e18L) return dbl_str(rt, v);
    long long N = (long long)(sc + 0.5L);
    char dg[40]; int k = ll_digits(N, dg);
    char out[64]; int o = 0;
    if (neg) out[o++] = '-';
    int ip = k - digits;
    if (ip <= 0) { out[o++] = '0'; if (digits) { out[o++] = '.'; for (int i = 0; i < -ip; i++) out[o++] = '0'; for (int i = 0; i < k; i++) out[o++] = dg[i]; } }
    else { for (int i = 0; i < ip; i++) out[o++] = dg[i]; if (digits) { out[o++] = '.'; for (int i = ip; i < k; i++) out[o++] = dg[i]; } }
    return dup_n(rt, out, o);
}

static const char *dbl_radix(jsrt *rt, double v, int radix) {
    if (v != v) return "NaN";
    if (d_isinf(v)) return v > 0 ? "Infinity" : "-Infinity";
    char out[80], t[80]; int o = 0, n = 0;
    int neg = v < 0; double a = neg ? -v : v;
    a = d_trunc(a);
    if (a >= 9.0e15) return dbl_str(rt, v);
    long double x = (long double)a;
    if (x == 0) t[n++] = '0';
    while (x >= 1.0L && n < 70) {
        long double q = (long double)(long long)(x / (long double)radix);
        int d = (int)(x - q * (long double)radix);
        t[n++] = (char)(d < 10 ? '0' + d : 'a' + d - 10);
        x = q;
    }
    if (neg) out[o++] = '-';
    while (n) out[o++] = t[--n];
    return dup_n(rt, out, o);
}

static const char *to_str(jsrt *rt, jsval v);
static jsval get_prop(jsrt *rt, jsval o, const char *name);
static jsval call_val(jsrt *rt, jsval fn, jsval this_, jsval *args, int n);

static const char *join_arr(jsrt *rt, jsobj *a, const char *sep) {
    int sl = w_len(sep), total = 0;
    const char *parts[256]; int np = a->len > 256 ? 256 : a->len;
    for (int i = 0; i < np; i++) {
        jsval e = a->arr[i];
        parts[i] = (e.t == JT_UNDEF || e.t == JT_NULL) ? "" : to_str(rt, e);
        total += w_len(parts[i]) + sl;
    }
    char *o = (char *)JA(rt, (uint32_t)total + 1);
    if (!o) return "";
    int k = 0;
    for (int i = 0; i < np; i++) {
        if (i) for (int j = 0; j < sl; j++) o[k++] = sep[j];
        for (const char *p = parts[i]; *p; p++) o[k++] = *p;
    }
    o[k] = 0;
    return o;
}

static const char *to_str(jsrt *rt, jsval v) {
    switch (v.t) {
    case JT_UNDEF: return "undefined";
    case JT_NULL: return "null";
    case JT_BOOL: return v.u.n ? "true" : "false";
    case JT_NUM: return num_str(rt, v.u.n);
    case JT_FLT: return dbl_str(rt, v.u.d);
    case JT_STR: return v.u.s;
    default: break;
    }
    jsobj *o = v.u.o;
    switch (o->cls) {
    case OC_ARRAY: return join_arr(rt, o, ",");
    case OC_FUNC: case OC_NATIVE: return "function () { [code] }";
    case OC_ERROR: {
        jsprop *n = find_prop(o, "name"), *m = find_prop(o, "message");
        char *r = (char *)JA(rt, 200);
        if (!r) return "Error";
        r[0] = 0;
        w_scat(r, 200, n ? to_str(rt, n->v) : "Error");
        if (m) { w_scat(r, 200, ": "); w_scat(r, 200, to_str(rt, m->v)); }
        return r;
    }
    case OC_DOM: return "[object HTMLElement]";
    case OC_PLAIN: {
        if (rt->depth < 30) {
            jsval f = get_prop(rt, v, "toString");
            if (f.t == JT_OBJ && f.u.o->cls == OC_FUNC && f.u.o->fn) {
                jsval r = call_val(rt, f, v, 0, 0);
                if (r.t != JT_OBJ && !rt->has_exc) return to_str(rt, r);
            }
        }
        return "[object Object]";
    }
    default: return "[object Object]";
    }
}

static int is_numstr(const char *s) {
    int i = 0;
    while (w_isspace(s[i])) i++;
    if (s[i] == '-' || s[i] == '+') i++;
    if (!w_isdigit(s[i])) return 0;
    while (w_isdigit(s[i])) i++;
    if (s[i] == '.') { i++; while (w_isdigit(s[i])) i++; }
    while (w_isspace(s[i])) i++;
    return s[i] == 0;
}

static int32_t to_num(jsrt *rt, jsval v) {
    (void)rt;
    switch (v.t) {
    case JT_BOOL: case JT_NUM: return v.u.n;
    case JT_FLT: return d_to_i32(v.u.d);
    case JT_STR: { if (!v.u.s[0]) return 0; return d_to_i32(str_to_dbl_full(v.u.s)); }
    default: return 0;
    }
}

static int truthy(jsval v) {
    switch (v.t) {
    case JT_UNDEF: case JT_NULL: return 0;
    case JT_BOOL: case JT_NUM: return v.u.n != 0;
    case JT_FLT: return v.u.d != 0 && v.u.d == v.u.d;
    case JT_STR: return v.u.s[0] != 0;
    default: return 1;
    }
}

static int strict_eq(jsval a, jsval b) {
    if (IS_NUM(a) && IS_NUM(b)) return to_dbl(a) == to_dbl(b);
    if (a.t != b.t) return 0;
    switch (a.t) {
    case JT_UNDEF: case JT_NULL: return 1;
    case JT_BOOL: case JT_NUM: return a.u.n == b.u.n;
    case JT_STR: return w_eq(a.u.s, b.u.s);
    default: return a.u.o == b.u.o;
    }
}

static int loose_eq(jsrt *rt, jsval a, jsval b) {
    if (a.t == b.t) return strict_eq(a, b);
    if ((a.t == JT_UNDEF || a.t == JT_NULL) && (b.t == JT_UNDEF || b.t == JT_NULL)) return 1;
    if (a.t == JT_UNDEF || a.t == JT_NULL || b.t == JT_UNDEF || b.t == JT_NULL) return 0;
    if (a.t == JT_OBJ || b.t == JT_OBJ) {
        if (a.t == JT_OBJ && b.t == JT_STR) return w_eq(to_str(rt, a), b.u.s);
        if (b.t == JT_OBJ && a.t == JT_STR) return w_eq(to_str(rt, b), a.u.s);
        return 0;
    }
    if (a.t == JT_STR && !is_numstr(a.u.s)) return 0;
    if (b.t == JT_STR && !is_numstr(b.u.s)) return 0;
    return to_dbl(a) == to_dbl(b);
}

static const char *concat2(jsrt *rt, const char *a, const char *b) {
    int la = w_len(a), lb = w_len(b);
    char *r = (char *)JA(rt, (uint32_t)(la + lb + 1));
    if (!r) { throw_err(rt, "RangeError", "out of memory"); return ""; }
    for (int i = 0; i < la; i++) r[i] = a[i];
    for (int i = 0; i < lb; i++) r[la + i] = b[i];
    r[la + lb] = 0;
    return r;
}

static jsobj *new_arr(jsrt *rt) { return new_obj(rt, OC_ARRAY); }

static void arr_push(jsrt *rt, jsobj *a, jsval v) {
    if (a->len >= a->cap) {
        int nc = a->cap ? a->cap * 2 : 8;
        jsval *na = (jsval *)JA(rt, (uint32_t)nc * sizeof(jsval));
        if (!na) { throw_err(rt, "RangeError", "out of memory"); return; }
        for (int i = 0; i < a->len; i++) na[i] = a->arr[i];
        a->arr = na; a->cap = nc;
    }
    a->arr[a->len++] = v;
}

enum {
    N_NUM = 1, N_STR, N_LIT, N_ID, N_ARR, N_OBJ, N_FUNC, N_MEMBER, N_INDEX, N_CALL, N_NEW, N_UNARY,
    N_UPDATE, N_BIN, N_LOGIC, N_COND, N_ASSIGN, N_SEQ, N_TMPL, N_THIS,
    N_VAR, N_DECL, N_EXPR, N_IF, N_WHILE, N_DOWHILE, N_FOR, N_FORIN, N_RET, N_BREAK, N_CONT,
    N_BLOCK, N_FUNCDECL, N_TRY, N_THROW, N_SWITCH, N_CASE, N_EMPTY, N_SPREAD, N_APAT, N_OPAT, N_CLASS, N_SUPER
};

enum {
    OP_ADD = 1, OP_SUB, OP_MUL, OP_DIV, OP_MOD, OP_LT, OP_GT, OP_LE, OP_GE, OP_EQ, OP_NE, OP_SEQ, OP_SNE,
    OP_BAND, OP_BOR, OP_BXOR, OP_SHL, OP_SHR, OP_USHR, OP_IN,
    OP_AND, OP_OR, OP_NULLISH,
    OP_NEG, OP_POS, OP_NOT, OP_BNOT, OP_TYPEOF, OP_VOID, OP_DELETE, OP_POW, OP_INSTANCEOF
};

typedef struct jn {
    uint8_t t, op, flag, flag2;
    struct jn *a, *b, *c, *d, *next;
    const char *s;
    int32_t n;
    double dv;
} jn;

enum { TK_EOF = 0, TK_NUM, TK_STR, TK_ID, TK_P, TK_TMPL };

typedef struct {
    jsrt       *rt;
    const char *src;
    int         pos;
    int         tk;
    char        tok[72];
    const char *sval;
    int32_t     num;
    double      numd;
    int         isflt;
    int         nl;
    int         err;
    char        errmsg[96];
    int         depth;
} PS;

static void perr(PS *p, const char *m) {
    if (!p->err) { p->err = 1; w_scopy(p->errmsg, sizeof p->errmsg, m); }
    p->tk = TK_EOF;
}

static int is_idstart(int c) { return w_isalpha(c) || c == '_' || c == '$' || c == '#' || (c & 0x80); }
static int is_idchar(int c) { return is_idstart(c) || w_isdigit(c); }

static void lex(PS *p) {
    const char *s = p->src;
    p->nl = 0;
    for (;;) {
        int c = s[p->pos];
        if (c == '\n') { p->nl = 1; p->pos++; }
        else if (w_isspace(c)) p->pos++;
        else if (c == '/' && s[p->pos + 1] == '/') { while (s[p->pos] && s[p->pos] != '\n') p->pos++; }
        else if (c == '/' && s[p->pos + 1] == '*') {
            p->pos += 2;
            while (s[p->pos] && !(s[p->pos] == '*' && s[p->pos + 1] == '/')) { if (s[p->pos] == '\n') p->nl = 1; p->pos++; }
            if (s[p->pos]) p->pos += 2;
        } else break;
    }
    int c = s[p->pos];
    p->sval = 0;
    if (!c) { p->tk = TK_EOF; p->tok[0] = 0; return; }
    if (w_isdigit(c) || (c == '.' && w_isdigit(s[p->pos + 1]))) {
        p->tk = TK_NUM;
        int v = 0;
        p->isflt = 0;
        if (c == '0' && (s[p->pos + 1] == 'x' || s[p->pos + 1] == 'X')) {
            p->pos += 2;
            for (;;) {
                int h = s[p->pos], d;
                if (h >= '0' && h <= '9') d = h - '0'; else if (h >= 'a' && h <= 'f') d = h - 'a' + 10; else if (h >= 'A' && h <= 'F') d = h - 'A' + 10; else break;
                v = v * 16 + d; p->pos++;
            }
        } else {
            int used = 0;
            double dv = parse_dbl(s + p->pos, &used);
            int is_int = 1;
            for (int i = 0; i < used; i++) if (s[p->pos + i] == '.' || s[p->pos + i] == 'e' || s[p->pos + i] == 'E') is_int = 0;
            p->pos += used > 0 ? used : 1;
            if (is_int && dv <= 2147483647.0) v = (int)dv;
            else { p->isflt = 1; p->numd = dv; }
        }
        p->num = v;
        return;
    }
    if (is_idstart(c)) {
        int n = 0;
        while (is_idchar(s[p->pos])) { if (n < 70) p->tok[n++] = s[p->pos]; p->pos++; }
        p->tok[n] = 0;
        p->tk = TK_ID;
        return;
    }
    if (c == '"' || c == '\'') {
        char q = (char)c;
        p->pos++;
        int start = p->pos, n = 0;
        while (s[p->pos] && s[p->pos] != q) { if (s[p->pos] == '\\' && s[p->pos + 1]) p->pos++; p->pos++; n++; }
        char *out = (char *)JA(p->rt, (uint32_t)(p->pos - start) + 2);
        if (!out) { perr(p, "out of memory"); return; }
        int o = 0;
        for (int i = start; i < p->pos; i++) {
            char ch = s[i];
            if (ch == '\\' && i + 1 < p->pos) {
                i++;
                switch (s[i]) {
                case 'n': out[o++] = '\n'; break;
                case 't': out[o++] = '\t'; break;
                case 'r': out[o++] = '\r'; break;
                case '0': out[o++] = 0; break;
                case 'x': { int v = 0, k = 0; while (k < 2 && i + 1 < p->pos) { int h = s[i + 1], d; if (h >= '0' && h <= '9') d = h - '0'; else if (h >= 'a' && h <= 'f') d = h - 'a' + 10; else if (h >= 'A' && h <= 'F') d = h - 'A' + 10; else break; v = v * 16 + d; i++; k++; } out[o++] = (char)v; break; }
                case 'u': { int v = 0, k = 0; while (k < 4 && i + 1 < p->pos) { int h = s[i + 1], d; if (h >= '0' && h <= '9') d = h - '0'; else if (h >= 'a' && h <= 'f') d = h - 'a' + 10; else if (h >= 'A' && h <= 'F') d = h - 'A' + 10; else break; v = v * 16 + d; i++; k++; } int r = web_cp_to_1251((uint32_t)v); out[o++] = (char)(r < 0 ? '?' : r); break; }
                default: out[o++] = s[i]; break;
                }
            } else out[o++] = ch;
        }
        out[o] = 0;
        if (s[p->pos] == q) p->pos++;
        p->sval = out; p->tk = TK_STR;
        return;
    }
    if (c == '`') {
        p->pos++;
        int start = p->pos, depth = 0;
        while (s[p->pos] && !(s[p->pos] == '`' && depth == 0)) {
            if (s[p->pos] == '\\' && s[p->pos + 1]) p->pos++;
            else if (s[p->pos] == '$' && s[p->pos + 1] == '{') { depth++; p->pos++; }
            else if (s[p->pos] == '}' && depth) depth--;
            p->pos++;
        }
        p->sval = dup_n(p->rt, s + start, p->pos - start);
        if (s[p->pos]) p->pos++;
        p->tk = TK_TMPL;
        return;
    }
    static const char *const ops[] = {
        ">>>=", "===", "!==", ">>>", "<<=", ">>=", "**=", "&&=", "||=", "?\?=", "...", "**",
        "==", "!=", "<=", ">=", "&&", "||", "??", "++", "--", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=",
        "<<", ">>", "=>", "?.", 0 };
    p->tk = TK_P;
    for (int i = 0; ops[i]; i++) {
        int l = w_len(ops[i]);
        if (w_neq(s + p->pos, ops[i], l)) {
            for (int k = 0; k < l; k++) p->tok[k] = ops[i][k];
            p->tok[l] = 0; p->pos += l;
            return;
        }
    }
    p->tok[0] = (char)c; p->tok[1] = 0; p->pos++;
}

static int isp(PS *p, const char *s) { return p->tk == TK_P && w_eq(p->tok, s); }
static int isk(PS *p, const char *s) { return p->tk == TK_ID && w_eq(p->tok, s); }
static int accept_p(PS *p, const char *s) { if (isp(p, s)) { lex(p); return 1; } return 0; }
static int accept_k(PS *p, const char *s) { if (isk(p, s)) { lex(p); return 1; } return 0; }
static void expect_p(PS *p, const char *s) {
    if (isp(p, s)) { lex(p); return; }
    char m[60]; m[0] = 0;
    w_scat(m, sizeof m, "SyntaxError: expected '"); w_scat(m, sizeof m, s); w_scat(m, sizeof m, "'");
    perr(p, m);
}

static jn *mk(PS *p, int t) {
    jn *n = (jn *)JA(p->rt, sizeof(jn));
    if (!n) { perr(p, "out of memory"); return 0; }
    n->t = (uint8_t)t;
    return n;
}

static const char *intern(PS *p, const char *s) { return dup_n(p->rt, s, -1); }

static jn *parse_expr(PS *p);
static jn *parse_assign(PS *p);
static jn *parse_stmt(PS *p);
static jn *parse_block(PS *p);

static const char *const kw_reserved[] = { "var", "let", "const", "function", "return", "if", "else", "for", "while", "do",
    "break", "continue", "new", "typeof", "delete", "void", "in", "of", "try", "catch", "finally", "throw", "switch", "case", "default", "this", "class", 0 };


static jn *parse_pattern(PS *p);
static jn *parse_class(PS *p);
static jn *parse_call(PS *p);

static jn *parse_pat_elem(PS *p) {
    jn *el;
    if (isp(p, "[") || isp(p, "{")) { p->depth++; el = parse_pattern(p); p->depth--; }
    else {
        if (p->tk != TK_ID) { perr(p, "SyntaxError: bad binding"); return 0; }
        el = mk(p, N_ID); if (!el) return 0;
        el->s = intern(p, p->tok); lex(p);
    }
    if (el && isp(p, "=")) { lex(p); el->c = parse_assign(p); }
    return el;
}

static jn *parse_pattern(PS *p) {
    if (p->err) return 0;
    if (p->depth > 40) { perr(p, "SyntaxError: too deeply nested"); return 0; }
    if (isp(p, "[")) {
        jn *pat = mk(p, N_APAT); if (!pat) return 0;
        lex(p);
        jn **tail = &pat->a;
        while (!p->err && !isp(p, "]") && p->tk != TK_EOF) {
            jn *el;
            if (isp(p, ",")) { el = mk(p, N_LIT); if (!el) return 0; el->n = 0; }
            else {
                int rest = 0;
                if (isp(p, "...")) { lex(p); rest = 1; }
                el = parse_pat_elem(p);
                if (!el) return 0;
                el->flag = (uint8_t)rest;
            }
            *tail = el; tail = &el->next;
            if (!accept_p(p, ",")) break;
        }
        expect_p(p, "]");
        return pat;
    }
    if (isp(p, "{")) {
        jn *pat = mk(p, N_OPAT); if (!pat) return 0;
        lex(p);
        jn **tail = &pat->a;
        while (!p->err && !isp(p, "}") && p->tk != TK_EOF) {
            jn *el = mk(p, N_ID); if (!el) return 0;
            if (isp(p, "...")) { lex(p); el->flag = 1; }
            if (p->tk != TK_ID && p->tk != TK_STR) { perr(p, "SyntaxError: bad binding"); return 0; }
            el->s = p->tk == TK_STR ? p->sval : intern(p, p->tok); lex(p);
            if (accept_p(p, ":")) {
                if (isp(p, "[") || isp(p, "{")) { p->depth++; el->b = parse_pattern(p); p->depth--; if (!el->b) return 0; }
                else {
                    if (p->tk != TK_ID) { perr(p, "SyntaxError: bad binding"); return 0; }
                    el->d = mk(p, N_ID); if (!el->d) return 0;
                    el->d->s = intern(p, p->tok); lex(p);
                }
            }
            if (isp(p, "=")) { lex(p); el->c = parse_assign(p); }
            *tail = el; tail = &el->next;
            if (!accept_p(p, ",")) break;
        }
        expect_p(p, "}");
        return pat;
    }
    perr(p, "SyntaxError: bad binding");
    return 0;
}

static void parse_params(PS *p, jn **head) {
    jn **tail = head;
    while (!p->err && !isp(p, ")") && p->tk != TK_EOF) {
        jn *id = mk(p, N_ID); if (!id) return;
        if (isp(p, "...")) { lex(p); id->flag = 1; }
        if (isp(p, "[") || isp(p, "{")) { id->s = ""; id->b = parse_pattern(p); if (!id->b) return; }
        else {
            if (p->tk != TK_ID) { perr(p, "SyntaxError: bad parameter"); return; }
            id->s = intern(p, p->tok); lex(p);
        }
        *tail = id; tail = &id->next;
        if (isp(p, "=")) { lex(p); id->a = parse_assign(p); }
        if (!accept_p(p, ",")) break;
    }
}


static jn *parse_class(PS *p) {
    jn *c = mk(p, N_CLASS); if (!c) return 0;
    lex(p);
    if (p->tk == TK_ID && !isk(p, "extends")) { c->s = intern(p, p->tok); lex(p); }
    if (isk(p, "extends")) { lex(p); c->a = parse_call(p); if (!c->a) return 0; }
    expect_p(p, "{");
    jn **tail = &c->b;
    while (!p->err && !isp(p, "}") && p->tk != TK_EOF) {
        if (accept_p(p, ";")) continue;
        jn *m = mk(p, N_ARR); if (!m) return 0;
        int is_static = 0, kind = 0;
        if (isk(p, "static")) { PS sv = *p; lex(p); if (isp(p, "(") || isp(p, "=")) *p = sv; else is_static = 1; }
        if (isk(p, "get") || isk(p, "set")) {
            int g = isk(p, "get"); PS sv = *p; lex(p);
            if (p->tk == TK_ID || p->tk == TK_STR || p->tk == TK_NUM) kind = g ? 1 : 2; else *p = sv;
        }
        if (p->tk != TK_ID && p->tk != TK_STR && p->tk != TK_NUM) { perr(p, "SyntaxError: bad class member"); return 0; }
        if (p->tk == TK_STR) m->s = p->sval;
        else if (p->tk == TK_NUM) m->s = num_str(p->rt, p->num);
        else m->s = intern(p, p->tok);
        lex(p);
        m->flag = (uint8_t)is_static;
        if (isp(p, "(")) {
            jn *f = mk(p, N_FUNC); if (!f) return 0;
            lex(p);
            parse_params(p, &f->a);
            expect_p(p, ")");
            f->b = parse_block(p);
            f->s = m->s;
            m->a = f;
            m->n = (!is_static && kind == 0 && w_eq(m->s, "constructor")) ? 4 : kind;
        } else {
            m->n = 3;
            if (isp(p, "=")) { lex(p); m->a = parse_assign(p); }
            accept_p(p, ";");
        }
        *tail = m; tail = &m->next;
    }
    expect_p(p, "}");
    return c;
}

static jn *parse_func(PS *p, int is_decl) {
    jn *f = mk(p, N_FUNC);
    if (!f) return 0;
    if (p->tk == TK_ID && !isp(p, "(")) { f->s = intern(p, p->tok); lex(p); }
    (void)is_decl;
    expect_p(p, "(");
    parse_params(p, &f->a);
    expect_p(p, ")");
    f->b = parse_block(p);
    return f;
}

static int arrow_ahead(PS *p) {
    const char *s = p->src;
    int i = p->pos, depth = 1;
    while (s[i] && depth) {
        if (s[i] == '(') depth++;
        else if (s[i] == ')') depth--;
        else if (s[i] == '"' || s[i] == '\'') { char q = s[i++]; while (s[i] && s[i] != q) { if (s[i] == '\\') i++; i++; } }
        i++;
    }
    while (w_isspace(s[i])) i++;
    return s[i] == '=' && s[i + 1] == '>';
}

static jn *parse_arrow_body(PS *p, jn *f) {
    if (isp(p, "{")) f->b = parse_block(p);
    else { f->b = parse_assign(p); f->flag = 1; }
    f->flag2 = 1;
    return f;
}

static jn *parse_tmpl(PS *p, const char *raw) {
    jn *t = mk(p, N_TMPL);
    if (!t) return 0;
    jn **tail = &t->a;
    int n = w_len(raw), i = 0;
    char *buf = (char *)JA(p->rt, (uint32_t)n + 1);
    if (!buf) return 0;
    int o = 0;
    while (i <= n) {
        if (i == n || (raw[i] == '$' && raw[i + 1] == '{')) {
            if (o || i == n) {
                jn *s = mk(p, N_STR); if (!s) return 0;
                buf[o] = 0; s->s = intern(p, buf); o = 0;
                *tail = s; tail = &s->next;
            }
            if (i == n) break;
            int j = i + 2, d = 1;
            while (j < n && d) { if (raw[j] == '{') d++; else if (raw[j] == '}') d--; if (d) j++; }
            const char *sub = dup_n(p->rt, raw + i + 2, j - i - 2);
            PS q = *p; q.src = sub; q.pos = 0; q.err = 0;
            lex(&q);
            jn *e = parse_expr(&q);
            if (q.err) { perr(p, q.errmsg); return 0; }
            *tail = e; tail = &e->next;
            i = j + 1;
            continue;
        }
        if (raw[i] == '\\' && i + 1 < n) {
            i++;
            char c = raw[i];
            buf[o++] = c == 'n' ? '\n' : c == 't' ? '\t' : c;
            i++;
            continue;
        }
        buf[o++] = raw[i++];
    }
    return t;
}

static jn *parse_primary(PS *p) {
    if (p->err) return 0;
    if (p->depth > 40) { perr(p, "SyntaxError: too deeply nested"); return 0; }
    jn *n;
    if (p->tk == TK_NUM) { n = mk(p, N_NUM); if (!n) return 0; n->n = p->num; n->dv = p->numd; n->flag = (uint8_t)p->isflt; lex(p); return n; }
    if (p->tk == TK_STR) { n = mk(p, N_STR); if (!n) return 0; n->s = p->sval; lex(p); return n; }
    if (p->tk == TK_TMPL) { const char *r = p->sval; lex(p); return parse_tmpl(p, r); }
    if (isp(p, "(")) {
        if (arrow_ahead(p)) {
            jn *f = mk(p, N_FUNC); if (!f) return 0;
            lex(p);
            parse_params(p, &f->a);
            expect_p(p, ")");
            expect_p(p, "=>");
            return parse_arrow_body(p, f);
        }
        lex(p);
        p->depth++;
        n = parse_expr(p);
        p->depth--;
        expect_p(p, ")");
        return n;
    }
    if (isp(p, "[")) {
        n = mk(p, N_ARR); if (!n) return 0;
        lex(p);
        jn **tail = &n->a;
        while (!p->err && !isp(p, "]") && p->tk != TK_EOF) {
            jn *e;
            if (isp(p, "...")) { lex(p); e = mk(p, N_SPREAD); if (!e) return 0; e->a = parse_assign(p); }
            else e = parse_assign(p);
            if (!e) return 0;
            *tail = e; tail = &e->next;
            if (!accept_p(p, ",")) break;
        }
        expect_p(p, "]");
        return n;
    }
    if (isp(p, "{")) {
        n = mk(p, N_OBJ); if (!n) return 0;
        lex(p);
        jn **tail = &n->a;
        while (!p->err && !isp(p, "}") && p->tk != TK_EOF) {
            jn *pr = mk(p, N_ARR); if (!pr) return 0;
            if (isp(p, "...")) {
                lex(p);
                pr->flag = 1; pr->a = parse_assign(p);
                *tail = pr; tail = &pr->next;
                if (!accept_p(p, ",")) break;
                continue;
            }
            int acc_kind = 0;
            if (isk(p, "get") || isk(p, "set")) {
                int g = isk(p, "get"); PS sv = *p; lex(p);
                if (p->tk == TK_ID || p->tk == TK_STR || p->tk == TK_NUM) acc_kind = g ? 1 : 2; else *p = sv;
            }
            if (p->tk == TK_ID || p->tk == TK_STR || p->tk == TK_NUM) {
                if (p->tk == TK_STR) pr->s = p->sval;
                else if (p->tk == TK_NUM) pr->s = num_str(p->rt, p->num);
                else pr->s = intern(p, p->tok);
                lex(p);
            } else { perr(p, "SyntaxError: bad object key"); return 0; }
            if (acc_kind) {
                jn *f = mk(p, N_FUNC); if (!f) return 0;
                expect_p(p, "(");
                parse_params(p, &f->a);
                expect_p(p, ")");
                f->b = parse_block(p);
                pr->a = f; pr->flag2 = 1; pr->n = acc_kind;
                *tail = pr; tail = &pr->next;
                if (!accept_p(p, ",")) break;
                continue;
            }
            if (accept_p(p, ":")) pr->a = parse_assign(p);
            else if (isp(p, "(")) {
                jn *f = mk(p, N_FUNC); if (!f) return 0;
                lex(p);
                parse_params(p, &f->a);
                expect_p(p, ")");
                f->b = parse_block(p);
                pr->a = f;
            } else {
                jn *id = mk(p, N_ID); if (!id) return 0;
                id->s = pr->s; pr->a = id;
            }
            *tail = pr; tail = &pr->next;
            if (!accept_p(p, ",")) break;
        }
        expect_p(p, "}");
        return n;
    }
    if (p->tk == TK_ID) {
        if (accept_k(p, "function")) return parse_func(p, 0);
        if (isk(p, "true") || isk(p, "false") || isk(p, "null") || isk(p, "undefined")) {
            n = mk(p, N_LIT); if (!n) return 0;
            n->n = isk(p, "undefined") ? 0 : isk(p, "null") ? 1 : isk(p, "true") ? 2 : 3;
            lex(p); return n;
        }
        if (isk(p, "this")) { n = mk(p, N_THIS); lex(p); return n; }
        if (isk(p, "super")) { n = mk(p, N_SUPER); lex(p); return n; }
        if (isk(p, "class")) return parse_class(p);
        for (int i = 0; kw_reserved[i]; i++)
            if (w_eq(p->tok, kw_reserved[i]) && !w_eq(p->tok, "of")) { perr(p, "SyntaxError: unexpected keyword"); return 0; }
        n = mk(p, N_ID); if (!n) return 0;
        n->s = intern(p, p->tok);
        lex(p);
        if (isp(p, "=>") && !p->nl) {
            jn *f = mk(p, N_FUNC); if (!f) return 0;
            jn *id = mk(p, N_ID); if (!id) return 0;
            id->s = n->s; f->a = id;
            lex(p);
            return parse_arrow_body(p, f);
        }
        return n;
    }
    char m[80]; m[0] = 0;
    w_scat(m, sizeof m, "SyntaxError: unexpected '"); w_scat(m, sizeof m, p->tok); w_scat(m, sizeof m, "'");
    perr(p, m);
    return 0;
}

static jn *parse_args(PS *p) {
    jn *head = 0, **tail = &head;
    while (!p->err && !isp(p, ")") && p->tk != TK_EOF) {
        jn *e;
        if (isp(p, "...")) { lex(p); e = mk(p, N_SPREAD); if (!e) return 0; e->a = parse_assign(p); }
        else e = parse_assign(p);
        if (!e) return 0;
        *tail = e; tail = &e->next;
        if (!accept_p(p, ",")) break;
    }
    expect_p(p, ")");
    return head;
}

static jn *parse_postfix(PS *p);

static jn *parse_call(PS *p) {
    jn *e;
    if (isk(p, "new")) {
        lex(p);
        jn *callee = isk(p, "new") ? parse_call(p) : parse_primary(p);
        while (callee && !p->err && (isp(p, ".") || isp(p, "["))) {
            jn *m;
            if (isp(p, ".")) {
                lex(p);
                if (p->tk != TK_ID) { perr(p, "SyntaxError: bad property name"); return 0; }
                m = mk(p, N_MEMBER); if (!m) return 0;
                m->a = callee; m->s = intern(p, p->tok); lex(p);
            } else {
                lex(p);
                m = mk(p, N_INDEX); if (!m) return 0;
                m->a = callee; p->depth++; m->b = parse_expr(p); p->depth--;
                expect_p(p, "]");
            }
            callee = m;
        }
        e = mk(p, N_NEW); if (!e) return 0;
        e->a = callee;
        if (isp(p, "(")) { lex(p); e->b = parse_args(p); }
    } else e = parse_primary(p);
    int in_opt = 0;
    while (e && !p->err) {
        if (isp(p, ".") || isp(p, "?.")) {
            int optd = isp(p, "?.");
            lex(p);
            if (optd && isp(p, "(")) {
                lex(p);
                jn *c = mk(p, N_CALL); if (!c) return 0;
                c->a = e; c->b = parse_args(p); c->flag = 1; in_opt = 1; e = c;
                continue;
            }
            if (optd && isp(p, "[")) {
                lex(p);
                jn *m = mk(p, N_INDEX); if (!m) return 0;
                m->a = e; p->depth++; m->b = parse_expr(p); p->depth--;
                expect_p(p, "]"); m->flag = 1; in_opt = 1; e = m;
                continue;
            }
            if (p->tk != TK_ID) { perr(p, "SyntaxError: bad property name"); return 0; }
            jn *m = mk(p, N_MEMBER); if (!m) return 0;
            m->a = e; m->s = intern(p, p->tok); lex(p);
            if (optd) { m->flag = 1; in_opt = 1; } else if (in_opt) m->flag2 = 1;
            e = m;
        } else if (isp(p, "[")) {
            lex(p);
            jn *m = mk(p, N_INDEX); if (!m) return 0;
            m->a = e; p->depth++; m->b = parse_expr(p); p->depth--;
            expect_p(p, "]"); if (in_opt) m->flag2 = 1; e = m;
        } else if (isp(p, "(")) {
            lex(p);
            jn *c = mk(p, N_CALL); if (!c) return 0;
            c->a = e; c->b = parse_args(p); if (in_opt) c->flag2 = 1; e = c;
        } else break;
    }
    return e;
}

static jn *parse_postfix(PS *p) {
    jn *e = parse_call(p);
    if (e && (isp(p, "++") || isp(p, "--")) && !p->nl) {
        jn *u = mk(p, N_UPDATE); if (!u) return 0;
        u->op = isp(p, "++") ? 1 : 2; u->flag = 0; u->a = e; lex(p);
        return u;
    }
    return e;
}

static jn *parse_unary(PS *p) {
    if (p->err) return 0;
    if (p->depth > 40) { perr(p, "SyntaxError: too deeply nested"); return 0; }
    int op = 0;
    if (isp(p, "!")) op = OP_NOT; else if (isp(p, "-")) op = OP_NEG; else if (isp(p, "+")) op = OP_POS;
    else if (isp(p, "~")) op = OP_BNOT; else if (isk(p, "typeof")) op = OP_TYPEOF; else if (isk(p, "void")) op = OP_VOID;
    else if (isk(p, "delete")) op = OP_DELETE;
    if (op) {
        lex(p);
        jn *u = mk(p, N_UNARY); if (!u) return 0;
        u->op = (uint8_t)op; p->depth++; u->a = parse_unary(p); p->depth--;
        return u;
    }
    if (isp(p, "++") || isp(p, "--")) {
        jn *u = mk(p, N_UPDATE); if (!u) return 0;
        u->op = isp(p, "++") ? 1 : 2; u->flag = 1; lex(p); u->a = parse_unary(p);
        return u;
    }
    return parse_postfix(p);
}

static int bin_prec(PS *p, int *op) {
    if (p->tk == TK_ID) { if (w_eq(p->tok, "in")) { *op = OP_IN; return 7; } if (w_eq(p->tok, "instanceof")) { *op = OP_INSTANCEOF; return 7; } return 0; }
    if (p->tk != TK_P) return 0;
    const char *t = p->tok;
    struct { const char *s; int op, prec; } tab[] = {
        {"??", OP_NULLISH, 1}, {"||", OP_OR, 1}, {"&&", OP_AND, 2}, {"|", OP_BOR, 3}, {"^", OP_BXOR, 4}, {"&", OP_BAND, 5},
        {"==", OP_EQ, 6}, {"!=", OP_NE, 6}, {"===", OP_SEQ, 6}, {"!==", OP_SNE, 6},
        {"<", OP_LT, 7}, {">", OP_GT, 7}, {"<=", OP_LE, 7}, {">=", OP_GE, 7},
        {"<<", OP_SHL, 8}, {">>", OP_SHR, 8}, {">>>", OP_USHR, 8},
        {"+", OP_ADD, 9}, {"-", OP_SUB, 9}, {"*", OP_MUL, 10}, {"/", OP_DIV, 10}, {"%", OP_MOD, 10}, {"**", OP_POW, 11}, {0, 0, 0}
    };
    for (int i = 0; tab[i].s; i++) if (w_eq(t, tab[i].s)) { *op = tab[i].op; return tab[i].prec; }
    return 0;
}

static jn *parse_bin(PS *p, int minp) {
    jn *l = parse_unary(p);
    for (;;) {
        int op = 0, pr = bin_prec(p, &op);
        if (!l || p->err || pr == 0 || pr < minp) return l;
        lex(p);
        jn *r = parse_bin(p, op == OP_POW ? pr : pr + 1);
        jn *n = mk(p, (op == OP_AND || op == OP_OR || op == OP_NULLISH) ? N_LOGIC : N_BIN);
        if (!n) return 0;
        n->op = (uint8_t)op; n->a = l; n->b = r; l = n;
    }
}

static jn *parse_cond(PS *p) {
    jn *c = parse_bin(p, 1);
    if (c && isp(p, "?")) {
        lex(p);
        jn *n = mk(p, N_COND); if (!n) return 0;
        n->a = c; n->b = parse_assign(p); expect_p(p, ":"); n->c = parse_assign(p);
        return n;
    }
    return c;
}


static jn *expr_to_pat(PS *p, jn *e) {
    if (!e) return 0;
    if (e->t == N_ID) { jn *id = mk(p, N_ID); if (!id) return 0; id->s = e->s; return id; }
    if (e->t == N_ARR) {
        jn *pat = mk(p, N_APAT); if (!pat) return 0;
        jn **tail = &pat->a;
        for (jn *el = e->a; el; el = el->next) {
            int rest = 0; jn *src = el;
            if (el->t == N_SPREAD) { rest = 1; src = el->a; }
            jn *x = (src->t == N_LIT) ? mk(p, N_LIT) : expr_to_pat(p, src);
            if (!x) { perr(p, "SyntaxError: invalid destructuring target"); return 0; }
            if (src->t == N_LIT) x->n = 0;
            x->flag = (uint8_t)rest;
            *tail = x; tail = &x->next;
        }
        return pat;
    }
    if (e->t == N_OBJ) {
        jn *pat = mk(p, N_OPAT); if (!pat) return 0;
        jn **tail = &pat->a;
        for (jn *pr = e->a; pr; pr = pr->next) {
            jn *el = mk(p, N_ID); if (!el) return 0;
            el->s = pr->s;
            if (pr->flag) { el->flag = 1; if (pr->a && pr->a->t == N_ID) el->s = pr->a->s; }
            else if (pr->a && pr->a->t == N_ID) { if (!w_eq(pr->a->s, pr->s)) { el->d = mk(p, N_ID); if (!el->d) return 0; el->d->s = pr->a->s; } }
            else if (pr->a && (pr->a->t == N_ARR || pr->a->t == N_OBJ)) { el->b = expr_to_pat(p, pr->a); if (!el->b) return 0; }
            else { perr(p, "SyntaxError: invalid destructuring target"); return 0; }
            *tail = el; tail = &el->next;
        }
        return pat;
    }
    perr(p, "SyntaxError: invalid destructuring target");
    return 0;
}

static jn *parse_assign(PS *p) {
    if (p->err) return 0;
    jn *l = parse_cond(p);
    if (l && p->tk == TK_P) {
        const char *t = p->tok;
        int op = -1;
        if (w_eq(t, "=")) op = 0;
        else if (w_eq(t, "+=")) op = OP_ADD; else if (w_eq(t, "-=")) op = OP_SUB; else if (w_eq(t, "*=")) op = OP_MUL;
        else if (w_eq(t, "**=")) op = OP_POW; else if (w_eq(t, "/=")) op = OP_DIV; else if (w_eq(t, "%=")) op = OP_MOD; else if (w_eq(t, "&=")) op = OP_BAND;
        else if (w_eq(t, "|=")) op = OP_BOR; else if (w_eq(t, "^=")) op = OP_BXOR; else if (w_eq(t, "<<=")) op = OP_SHL;
        else if (w_eq(t, ">>=")) op = OP_SHR; else if (w_eq(t, "||=")) op = OP_OR; else if (w_eq(t, "&&=")) op = OP_AND;
        else if (w_eq(t, "?\?=")) op = OP_NULLISH;
        if (op == 0 && l && (l->t == N_ARR || l->t == N_OBJ)) {
            jn *pat = expr_to_pat(p, l);
            if (!pat) return 0;
            lex(p);
            jn *n = mk(p, N_ASSIGN); if (!n) return 0;
            n->c = pat; n->b = parse_assign(p);
            return n;
        }
        if (op >= 0) {
            if (l->t != N_ID && l->t != N_MEMBER && l->t != N_INDEX) { perr(p, "SyntaxError: invalid assignment target"); return 0; }
            lex(p);
            jn *n = mk(p, N_ASSIGN); if (!n) return 0;
            n->op = (uint8_t)op; n->a = l; n->b = parse_assign(p);
            return n;
        }
    }
    return l;
}

static jn *parse_expr(PS *p) {
    jn *e = parse_assign(p);
    while (e && isp(p, ",") && !p->err) {
        lex(p);
        jn *n = mk(p, N_SEQ); if (!n) return 0;
        n->a = e; n->b = parse_assign(p); e = n;
    }
    return e;
}

static void end_stmt(PS *p) {
    if (accept_p(p, ";")) return;
    if (isp(p, "}") || p->tk == TK_EOF || p->nl) return;
    perr(p, "SyntaxError: missing ;");
}

static jn *parse_block(PS *p) {
    jn *b = mk(p, N_BLOCK);
    if (!b) return 0;
    expect_p(p, "{");
    jn **tail = &b->a;
    while (!p->err && !isp(p, "}") && p->tk != TK_EOF) {
        jn *s = parse_stmt(p);
        if (!s) break;
        if ((s->t == N_VAR && s->flag != 0) || s->t == N_FUNCDECL) b->flag = 1;
        *tail = s; tail = &s->next;
    }
    expect_p(p, "}");
    return b;
}

static jn *parse_var(PS *p, int kind, int in_for) {
    jn *v = mk(p, N_VAR);
    if (!v) return 0;
    v->flag = (uint8_t)kind;
    jn **tail = &v->a;
    for (;;) {
        jn *d = mk(p, N_DECL); if (!d) return 0;
        if (isp(p, "[") || isp(p, "{")) { d->b = parse_pattern(p); if (!d->b) return 0; }
        else {
            if (p->tk != TK_ID) { perr(p, "SyntaxError: bad variable name"); return 0; }
            d->s = intern(p, p->tok); lex(p);
        }
        if (!(in_for && (isk(p, "of") || isk(p, "in"))) && accept_p(p, "=")) d->a = parse_assign(p);
        *tail = d; tail = &d->next;
        if (!accept_p(p, ",")) break;
    }
    return v;
}

static jn *parse_stmt(PS *p) {
    if (p->err) return 0;
    if (p->depth > 40) { perr(p, "SyntaxError: too deeply nested"); return 0; }
    jn *n;
    if (isp(p, "{")) { p->depth++; n = parse_block(p); p->depth--; return n; }
    if (accept_p(p, ";")) return mk(p, N_EMPTY);
    if (p->tk == TK_ID) {
        if (isk(p, "var") || isk(p, "let") || isk(p, "const")) {
            int kind = isk(p, "var") ? 0 : isk(p, "let") ? 1 : 2;
            lex(p);
            n = parse_var(p, kind, 0);
            end_stmt(p);
            return n;
        }
        if (isk(p, "class")) {
            jn *cl = parse_class(p); if (!cl) return 0;
            jn *v = mk(p, N_VAR); jn *d = mk(p, N_DECL);
            if (!v || !d) return 0;
            v->flag = 1; v->a = d; d->s = cl->s; d->a = cl;
            return v;
        }
        if (isk(p, "function")) {
            lex(p);
            n = mk(p, N_FUNCDECL); if (!n) return 0;
            n->a = parse_func(p, 1);
            if (n->a) n->s = n->a->s;
            return n;
        }
        if (isk(p, "if")) {
            lex(p); n = mk(p, N_IF); if (!n) return 0;
            expect_p(p, "("); n->a = parse_expr(p); expect_p(p, ")");
            p->depth++; n->b = parse_stmt(p);
            if (accept_k(p, "else")) n->c = parse_stmt(p);
            p->depth--;
            return n;
        }
        if (isk(p, "while")) {
            lex(p); n = mk(p, N_WHILE); if (!n) return 0;
            expect_p(p, "("); n->a = parse_expr(p); expect_p(p, ")");
            p->depth++; n->b = parse_stmt(p); p->depth--;
            return n;
        }
        if (isk(p, "do")) {
            lex(p); n = mk(p, N_DOWHILE); if (!n) return 0;
            p->depth++; n->b = parse_stmt(p); p->depth--;
            if (!accept_k(p, "while")) { perr(p, "SyntaxError: expected while"); return 0; }
            expect_p(p, "("); n->a = parse_expr(p); expect_p(p, ")");
            accept_p(p, ";");
            return n;
        }
        if (isk(p, "for")) {
            lex(p);
            expect_p(p, "(");
            jn *init = 0;
            if (isk(p, "var") || isk(p, "let") || isk(p, "const")) {
                int kind = isk(p, "var") ? 0 : isk(p, "let") ? 1 : 2;
                lex(p);
                init = parse_var(p, kind, 1);
                if (init && (isk(p, "of") || isk(p, "in"))) {
                    n = mk(p, N_FORIN); if (!n) return 0;
                    n->flag = isk(p, "of") ? 1 : 0; n->flag2 = 1; n->s = init->a->s; n->c = init->a->b;
                    lex(p); n->a = parse_expr(p); expect_p(p, ")");
                    p->depth++; n->b = parse_stmt(p); p->depth--;
                    return n;
                }
            } else if (!isp(p, ";")) {
                init = parse_expr(p);
                if (init && init->t == N_ID && (isk(p, "of") || isk(p, "in"))) {
                    n = mk(p, N_FORIN); if (!n) return 0;
                    n->flag = isk(p, "of") ? 1 : 0; n->s = init->s;
                    lex(p); n->a = parse_expr(p); expect_p(p, ")");
                    p->depth++; n->b = parse_stmt(p); p->depth--;
                    return n;
                }
            }
            n = mk(p, N_FOR); if (!n) return 0;
            n->a = init;
            expect_p(p, ";");
            if (!isp(p, ";")) n->b = parse_expr(p);
            expect_p(p, ";");
            if (!isp(p, ")")) n->c = parse_expr(p);
            expect_p(p, ")");
            p->depth++; n->d = parse_stmt(p); p->depth--;
            return n;
        }
        if (isk(p, "return")) {
            lex(p); n = mk(p, N_RET); if (!n) return 0;
            if (!isp(p, ";") && !isp(p, "}") && p->tk != TK_EOF && !p->nl) n->a = parse_expr(p);
            end_stmt(p);
            return n;
        }
        if (isk(p, "break")) { lex(p); n = mk(p, N_BREAK); end_stmt(p); return n; }
        if (isk(p, "continue")) { lex(p); n = mk(p, N_CONT); end_stmt(p); return n; }
        if (isk(p, "throw")) { lex(p); n = mk(p, N_THROW); if (!n) return 0; n->a = parse_expr(p); end_stmt(p); return n; }
        if (isk(p, "try")) {
            lex(p); n = mk(p, N_TRY); if (!n) return 0;
            n->a = parse_block(p);
            if (accept_k(p, "catch")) {
                if (accept_p(p, "(")) { if (p->tk == TK_ID) { n->s = intern(p, p->tok); lex(p); } expect_p(p, ")"); }
                n->b = parse_block(p);
            }
            if (accept_k(p, "finally")) n->c = parse_block(p);
            return n;
        }
        if (isk(p, "switch")) {
            lex(p); n = mk(p, N_SWITCH); if (!n) return 0;
            expect_p(p, "("); n->a = parse_expr(p); expect_p(p, ")");
            expect_p(p, "{");
            jn **tail = &n->b;
            while (!p->err && !isp(p, "}") && p->tk != TK_EOF) {
                jn *c = mk(p, N_CASE); if (!c) return 0;
                if (accept_k(p, "case")) c->a = parse_expr(p);
                else if (!accept_k(p, "default")) { perr(p, "SyntaxError: expected case"); return 0; }
                expect_p(p, ":");
                jn **st = &c->b;
                while (!p->err && !isk(p, "case") && !isk(p, "default") && !isp(p, "}") && p->tk != TK_EOF) {
                    jn *s = parse_stmt(p); if (!s) break;
                    *st = s; st = &s->next;
                }
                *tail = c; tail = &c->next;
            }
            expect_p(p, "}");
            return n;
        }
    }
    n = mk(p, N_EXPR);
    if (!n) return 0;
    n->a = parse_expr(p);
    if (p->err) return 0;
    end_stmt(p);
    return n;
}

static jn *parse_program(jsrt *rt, const char *src, char *err, int errsz) {
    PS p;
    p.rt = rt; p.src = src; p.pos = 0; p.err = 0; p.depth = 0; p.errmsg[0] = 0;
    lex(&p);
    jn *b = mk(&p, N_BLOCK);
    jn **tail = b ? &b->a : 0;
    while (b && !p.err && p.tk != TK_EOF) {
        jn *s = parse_stmt(&p);
        if (!s) break;
        *tail = s; tail = &s->next;
    }
    if (p.err) { w_scopy(err, errsz, p.errmsg); return 0; }
    return b;
}

static jscope *new_scope(jsrt *rt, jscope *parent, int is_func) {
    jscope *s = (jscope *)JA(rt, sizeof(jscope));
    if (!s) { throw_err(rt, "RangeError", "out of memory"); return 0; }
    s->parent = parent; s->is_func = is_func;
    return s;
}

static jsvar *scope_find(jscope *sc, const char *name) {
    for (; sc; sc = sc->parent)
        for (jsvar *v = sc->vars; v; v = v->next) if (w_eq(v->name, name)) return v;
    return 0;
}

static void scope_def(jsrt *rt, jscope *sc, const char *name, jsval v) {
    for (jsvar *x = sc->vars; x; x = x->next) if (w_eq(x->name, name)) { x->v = v; return; }
    jsvar *x = (jsvar *)JA(rt, sizeof(jsvar));
    if (!x) { throw_err(rt, "RangeError", "out of memory"); return; }
    x->name = name; x->v = v; x->next = sc->vars; sc->vars = x;
}

static jscope *func_scope(jscope *sc) { while (sc->parent && !sc->is_func) sc = sc->parent; return sc; }

static jsval scope_this(jscope *sc) { return func_scope(sc)->this_; }

enum {
    NF_ALERT = 1, NF_CONFIRM, NF_PROMPT, NF_SETTIMEOUT, NF_SETINTERVAL, NF_CLEARTIMER, NF_PARSEINT, NF_ISNAN, NF_NUMBER, NF_STRING,
    NF_BOOLEAN, NF_RAF, NF_ERROR, NF_ERROR_TYPE, NF_ERROR_RANGE, NF_ERROR_SYNTAX, NF_ERROR_REF, NF_ARRAY, NF_OBJECT, NF_PARSEFLOAT, NF_ISFINITE,
    NF_LOG, NF_ERRLOG,
    NF_FLOOR, NF_ABS, NF_MAX, NF_MIN, NF_POW, NF_SQRT, NF_RANDOM, NF_SIGN,
    NF_CEIL, NF_ROUND, NF_TRUNC, NF_MLOG, NF_LOG2, NF_LOG10, NF_EXP, NF_SIN, NF_COS, NF_TAN, NF_ATAN, NF_ATAN2, NF_ASIN, NF_ACOS, NF_HYPOT,
    NF_STRINGIFY, NF_KEYS, NF_VALUES, NF_ISARRAY, NF_FROMCHARCODE, NF_NOW,
    NF_JSON_PARSE, NF_O_CREATE, NF_O_ENTRIES, NF_O_ASSIGN, NF_A_FROM, NF_N_ISINT, NF_N_ISFINITE, NF_N_ISNAN,
    NF_S_CHARAT, NF_S_CHARCODE, NF_S_INDEXOF, NF_S_LASTINDEXOF, NF_S_SLICE, NF_S_SUBSTRING, NF_S_SUBSTR, NF_S_UPPER, NF_S_LOWER,
    NF_S_TRIM, NF_S_SPLIT, NF_S_REPLACE, NF_S_REPLACEALL, NF_S_INCLUDES, NF_S_STARTS, NF_S_ENDS, NF_S_REPEAT, NF_S_PADSTART,
    NF_S_PADEND, NF_S_CONCAT, NF_TOSTRING, NF_TOFIXED,
    NF_A_PUSH, NF_A_POP, NF_A_SHIFT, NF_A_UNSHIFT, NF_A_JOIN, NF_A_SLICE, NF_A_SPLICE, NF_A_REVERSE, NF_A_FOREACH, NF_A_MAP,
    NF_A_FILTER, NF_A_CONCAT, NF_A_SORT, NF_A_FIND, NF_A_FINDINDEX, NF_A_SOME, NF_A_EVERY, NF_A_REDUCE, NF_A_INDEXOF, NF_A_INCLUDES,
    NF_E_APPEND, NF_E_REMOVECHILD, NF_E_REMOVE, NF_E_SETATTR, NF_E_GETATTR, NF_E_RMATTR, NF_E_HASATTR, NF_E_ADDLISTENER,
    NF_E_RMLISTENER, NF_E_QS, NF_E_QSA, NF_E_BYCLASS, NF_E_BYTAG, NF_E_FOCUS, NF_E_BLUR, NF_E_CLICK, NF_E_INSERTBEFORE, NF_E_CONTAINS, NF_E_NOOP, NF_E_MATCHES, NF_E_CLOSEST, NF_E_RECT,
    NF_D_BYID, NF_D_CREATE, NF_D_CREATETEXT, NF_D_WRITE,
    NF_CL_ADD, NF_CL_REMOVE, NF_CL_TOGGLE, NF_CL_CONTAINS,
    NF_EV_PREVENT, NF_EV_STOP,
    NF_ST_GET, NF_ST_SET, NF_ST_REMOVE, NF_ST_CLEAR,
    NF_LOC_RELOAD, NF_LOC_ASSIGN,
    NF_FN_CALL, NF_FN_APPLY,
    NF_MICRO, NF_MATCHMEDIA, NF_COMPUTED, NF_STYLE_SET, NF_STYLE_GET, NF_A_AT, NF_S_AT, NF_STYLE_REMOVE,
    NF_COUNT
};

typedef struct { const char *ns, *name; int id; } natdef_t;

static const natdef_t natdefs[] = {
    {"", "alert", NF_ALERT}, {"", "confirm", NF_CONFIRM}, {"", "prompt", NF_PROMPT},
    {"", "setTimeout", NF_SETTIMEOUT}, {"", "setInterval", NF_SETINTERVAL},
    {"", "clearTimeout", NF_CLEARTIMER}, {"", "clearInterval", NF_CLEARTIMER},
    {"", "parseInt", NF_PARSEINT}, {"", "parseFloat", NF_PARSEFLOAT}, {"", "isNaN", NF_ISNAN}, {"", "isFinite", NF_ISFINITE},
    {"", "Number", NF_NUMBER}, {"", "String", NF_STRING}, {"", "Boolean", NF_BOOLEAN},
    {"", "requestAnimationFrame", NF_RAF}, {"", "cancelAnimationFrame", NF_CLEARTIMER},
    {"", "queueMicrotask", NF_MICRO}, {"", "matchMedia", NF_MATCHMEDIA}, {"", "getComputedStyle", NF_COMPUTED}, {"", "Error", NF_ERROR}, {"", "TypeError", NF_ERROR_TYPE}, {"", "RangeError", NF_ERROR_RANGE},
    {"", "SyntaxError", NF_ERROR_SYNTAX}, {"", "ReferenceError", NF_ERROR_REF}, {"", "Array", NF_ARRAY}, {"", "Object", NF_OBJECT},
    {"console", "log", NF_LOG}, {"console", "info", NF_LOG}, {"console", "debug", NF_LOG},
    {"console", "warn", NF_ERRLOG}, {"console", "error", NF_ERRLOG},
    {"Math", "floor", NF_FLOOR}, {"Math", "ceil", NF_CEIL}, {"Math", "round", NF_ROUND}, {"Math", "trunc", NF_TRUNC},
    {"Math", "log", NF_MLOG}, {"Math", "log2", NF_LOG2}, {"Math", "log10", NF_LOG10}, {"Math", "exp", NF_EXP},
    {"Math", "sin", NF_SIN}, {"Math", "cos", NF_COS}, {"Math", "tan", NF_TAN}, {"Math", "atan", NF_ATAN}, {"Math", "atan2", NF_ATAN2},
    {"Math", "asin", NF_ASIN}, {"Math", "acos", NF_ACOS}, {"Math", "hypot", NF_HYPOT},
    {"Math", "abs", NF_ABS}, {"Math", "max", NF_MAX}, {"Math", "min", NF_MIN}, {"Math", "pow", NF_POW},
    {"Math", "sqrt", NF_SQRT}, {"Math", "random", NF_RANDOM}, {"Math", "sign", NF_SIGN},
    {"JSON", "stringify", NF_STRINGIFY}, {"JSON", "parse", NF_JSON_PARSE},
    {"Object", "keys", NF_KEYS}, {"Object", "values", NF_VALUES}, {"Object", "create", NF_O_CREATE}, {"Object", "entries", NF_O_ENTRIES}, {"Object", "assign", NF_O_ASSIGN},
    {"Array", "isArray", NF_ISARRAY}, {"Array", "from", NF_A_FROM}, {"String", "fromCharCode", NF_FROMCHARCODE}, {"Date", "now", NF_NOW},
    {"Number", "isInteger", NF_N_ISINT}, {"Number", "isSafeInteger", NF_N_ISINT}, {"Number", "isFinite", NF_N_ISFINITE}, {"Number", "isNaN", NF_N_ISNAN},
    {"Number", "parseFloat", NF_PARSEFLOAT}, {"Number", "parseInt", NF_PARSEINT},
    {"$str", "at", NF_S_AT}, {"$str", "charAt", NF_S_CHARAT}, {"$str", "charCodeAt", NF_S_CHARCODE}, {"$str", "indexOf", NF_S_INDEXOF},
    {"$str", "lastIndexOf", NF_S_LASTINDEXOF}, {"$str", "slice", NF_S_SLICE}, {"$str", "substring", NF_S_SUBSTRING},
    {"$str", "substr", NF_S_SUBSTR}, {"$str", "toUpperCase", NF_S_UPPER}, {"$str", "toLowerCase", NF_S_LOWER},
    {"$str", "trim", NF_S_TRIM}, {"$str", "split", NF_S_SPLIT}, {"$str", "replace", NF_S_REPLACE},
    {"$str", "replaceAll", NF_S_REPLACEALL}, {"$str", "includes", NF_S_INCLUDES}, {"$str", "startsWith", NF_S_STARTS},
    {"$str", "endsWith", NF_S_ENDS}, {"$str", "repeat", NF_S_REPEAT}, {"$str", "padStart", NF_S_PADSTART},
    {"$str", "padEnd", NF_S_PADEND}, {"$str", "concat", NF_S_CONCAT}, {"$str", "toString", NF_TOSTRING},
    {"$num", "toString", NF_TOSTRING}, {"$num", "toFixed", NF_TOFIXED},
    {"$arr", "at", NF_A_AT}, {"$arr", "push", NF_A_PUSH}, {"$arr", "pop", NF_A_POP}, {"$arr", "shift", NF_A_SHIFT}, {"$arr", "unshift", NF_A_UNSHIFT},
    {"$arr", "join", NF_A_JOIN}, {"$arr", "slice", NF_A_SLICE}, {"$arr", "splice", NF_A_SPLICE}, {"$arr", "reverse", NF_A_REVERSE},
    {"$arr", "forEach", NF_A_FOREACH}, {"$arr", "map", NF_A_MAP}, {"$arr", "filter", NF_A_FILTER}, {"$arr", "concat", NF_A_CONCAT},
    {"$arr", "sort", NF_A_SORT}, {"$arr", "find", NF_A_FIND}, {"$arr", "findIndex", NF_A_FINDINDEX}, {"$arr", "some", NF_A_SOME},
    {"$arr", "every", NF_A_EVERY}, {"$arr", "reduce", NF_A_REDUCE}, {"$arr", "indexOf", NF_A_INDEXOF},
    {"$arr", "includes", NF_A_INCLUDES}, {"$arr", "toString", NF_TOSTRING},
    {"$el", "appendChild", NF_E_APPEND}, {"$el", "append", NF_E_APPEND}, {"$el", "removeChild", NF_E_REMOVECHILD},
    {"$el", "remove", NF_E_REMOVE}, {"$el", "setAttribute", NF_E_SETATTR}, {"$el", "getAttribute", NF_E_GETATTR},
    {"$el", "removeAttribute", NF_E_RMATTR}, {"$el", "hasAttribute", NF_E_HASATTR},
    {"$el", "addEventListener", NF_E_ADDLISTENER}, {"$el", "removeEventListener", NF_E_RMLISTENER},
    {"$el", "querySelector", NF_E_QS}, {"$el", "querySelectorAll", NF_E_QSA}, {"$el", "getElementsByClassName", NF_E_BYCLASS},
    {"$el", "getElementsByTagName", NF_E_BYTAG}, {"$el", "focus", NF_E_FOCUS}, {"$el", "blur", NF_E_BLUR},
    {"$el", "click", NF_E_CLICK}, {"$el", "insertBefore", NF_E_INSERTBEFORE}, {"$el", "contains", NF_E_CONTAINS},
    {"$el", "scrollIntoView", NF_E_NOOP}, {"$el", "select", NF_E_NOOP},
    {"$el", "matches", NF_E_MATCHES}, {"$el", "closest", NF_E_CLOSEST}, {"$el", "getBoundingClientRect", NF_E_RECT},
    {"$doc", "getElementById", NF_D_BYID}, {"$doc", "querySelector", NF_E_QS}, {"$doc", "querySelectorAll", NF_E_QSA},
    {"$doc", "createElement", NF_D_CREATE}, {"$doc", "createTextNode", NF_D_CREATETEXT},
    {"$doc", "getElementsByClassName", NF_E_BYCLASS}, {"$doc", "getElementsByTagName", NF_E_BYTAG},
    {"$doc", "removeEventListener", NF_E_RMLISTENER}, {"$doc", "addEventListener", NF_E_ADDLISTENER}, {"$doc", "write", NF_D_WRITE},
    {"$win", "addEventListener", NF_E_ADDLISTENER}, {"$win", "removeEventListener", NF_E_RMLISTENER},
    {"$style", "setProperty", NF_STYLE_SET}, {"$style", "getPropertyValue", NF_STYLE_GET}, {"$style", "removeProperty", NF_STYLE_REMOVE},
    {"$cl", "add", NF_CL_ADD}, {"$cl", "remove", NF_CL_REMOVE}, {"$cl", "toggle", NF_CL_TOGGLE}, {"$cl", "contains", NF_CL_CONTAINS},
    {"$ev", "preventDefault", NF_EV_PREVENT}, {"$ev", "stopPropagation", NF_EV_STOP},
    {"$store", "getItem", NF_ST_GET}, {"$store", "setItem", NF_ST_SET}, {"$store", "removeItem", NF_ST_REMOVE}, {"$store", "clear", NF_ST_CLEAR},
    {"$loc", "reload", NF_LOC_RELOAD}, {"$loc", "assign", NF_LOC_ASSIGN}, {"$loc", "replace", NF_LOC_ASSIGN},
    {"$fn", "call", NF_FN_CALL}, {"$fn", "apply", NF_FN_APPLY},
    {0, 0, 0}
};

static jsobj *native_obj(jsrt *rt, int id) {
    if (rt->nat_objs[id]) return rt->nat_objs[id];
    jsobj *o = new_obj(rt, OC_NATIVE);
    if (o) { o->nat = (int16_t)id; rt->nat_objs[id] = o; }
    return o;
}

static jsval method_lookup(jsrt *rt, const char *ns, const char *name) {
    for (int i = 0; natdefs[i].ns; i++)
        if (w_eq(natdefs[i].ns, ns) && w_eq(natdefs[i].name, name)) {
            jsobj *o = native_obj(rt, natdefs[i].id);
            return o ? mk_obj(o) : UNDEF;
        }
    return UNDEF;
}

static jsval wrap_node(jsrt *rt, wnode *n) {
    if (!n) return mk_null();
    if (n->js) return mk_obj(n->js);
    jsobj *o = new_obj(rt, OC_DOM);
    if (!o) return mk_null();
    o->node = n;
    n->js = o;
    return mk_obj(o);
}

static int ev_from_name(const char *t) {
    if (w_eq(t, "click") || w_eq(t, "dblclick") || w_eq(t, "mousedown") || w_eq(t, "mouseup")) return WEV_CLICK;
    if (w_eq(t, "input")) return WEV_INPUT;
    if (w_eq(t, "change")) return WEV_CHANGE;
    if (w_eq(t, "keydown") || w_eq(t, "keyup") || w_eq(t, "keypress")) return WEV_KEYDOWN;
    if (w_eq(t, "submit")) return WEV_SUBMIT;
    if (w_eq(t, "load")) return WEV_LOAD;
    if (w_eq(t, "DOMContentLoaded")) return WEV_DOMREADY;
    if (w_eq(t, "focus")) return WEV_FOCUS;
    if (w_eq(t, "blur")) return WEV_BLUR;
    return 0;
}

static const char *ev_attr(int ev) {
    switch (ev) {
    case WEV_CLICK: return "onclick"; case WEV_INPUT: return "oninput"; case WEV_CHANGE: return "onchange";
    case WEV_KEYDOWN: return "onkeydown"; case WEV_SUBMIT: return "onsubmit"; case WEV_LOAD: return "onload";
    case WEV_FOCUS: return "onfocus"; case WEV_BLUR: return "onblur";
    }
    return "";
}

static void add_listener_to(jsrt *rt, wlistener **pp, int type, jsobj *fn) {
    if (!fn || (fn->cls != OC_FUNC && fn->cls != OC_NATIVE)) return;
    for (wlistener *x=*pp;x;x=x->next) if (x->fn==fn && x->type==type) return;
    wlistener *l = (wlistener *)JA(rt, sizeof(wlistener));
    if (!l) return;
    l->type = type; l->fn = fn;
    while (*pp) pp = &(*pp)->next;
    *pp = l;
}

static void add_listener(jsrt *rt, wnode *n, int type, jsobj *fn) {
    add_listener_to(rt, n ? &n->listeners : &rt->doc_listeners, type, fn);
}

int js_has_handler(wnode *n) {
    if (dom_attr(n, "onclick")) return 1;
    for (wlistener *l = n->listeners; l; l = l->next) if (l->type == WEV_CLICK) return 1;
    return 0;
}

static const char *camel_to_kebab(jsrt *rt, const char *s) {
    char *o = (char *)JA(rt, (uint32_t)w_len(s) * 2 + 1);
    if (!o) return s;
    int k = 0;
    for (; *s; s++) {
        if (*s >= 'A' && *s <= 'Z') { o[k++] = '-'; o[k++] = (char)(*s + 32); } else o[k++] = *s;
    }
    o[k] = 0;
    return o;
}

static void style_set(jsrt *rt, wnode *n, const char *prop, const char *val) {
    const char *old = dom_attr(n, "style"); if (!old) old="";
    const char *k = camel_to_kebab(rt,prop);
    int l=w_len(old), kl=w_len(k), vl=w_len(val);
    char *out=(char*)web_raw_alloc((uint32_t)l+kl+vl+4);
    if (!out) return;
    int i=0,o=0;
    while(i<l) {
        int a=i, dep=0; char q=0;
        while(i<l) {
            char c=old[i];
            if(q) { if(c==92 && i+1<l) i++; else if(c==q) q=0; }
            else if(c=='"' || c==39) q=c;
            else if(c=='(') dep++;
            else if(c==')' && dep) dep--;
            else if(c==';' && !dep) break;
            i++;
        }
        int e=i; if(i<l) i++;
        int x=a; while(x<e && w_isspace(old[x])) x++;
        int y=x; while(y<e && old[y]!=':') y++;
        int end=y; while(end>x && w_isspace(old[end-1])) end--;
        if (y<e && end-x==kl && w_neq(old+x,k,kl)) continue;
        for(int j=a;j<e;j++) out[o++]=old[j];
        if(e>a) out[o++]=';';
    }
    if(vl) { for(int j=0;j<kl;j++) out[o++]=k[j]; out[o++]=':'; for(int j=0;j<vl;j++) out[o++]=val[j]; }
    out[o]=0;
    if (!w_eq(old,out)) { dom_set_attr(rt->pg,n,"style",out); dirty(rt); }
    web_raw_free(out);
}

static const char *style_get(jsrt *rt, wnode *n, const char *prop) {
    const char *st = dom_attr(n, "style");
    if (!st) return "";
    const char *k = camel_to_kebab(rt, prop);
    int kl = w_len(k), best_s = -1, best_e = -1;
    int i = 0, l = w_len(st);
    while (i < l) {
        int a = i;
        while (i < l && st[i] != ';') i++;
        int b = i; i++;
        while (a < b && w_isspace(st[a])) a++;
        if (b - a > kl && w_nieq(st + a, k, kl)) {
            int c = a + kl;
            while (c < b && w_isspace(st[c])) c++;
            if (c < b && st[c] == ':') { c++; while (c < b && w_isspace(st[c])) c++; int e = b; while (e > c && w_isspace(st[e - 1])) e--; best_s = c; best_e = e; }
        }
    }
    return best_s < 0 ? "" : dup_n(rt, st + best_s, best_e - best_s);
}

static void class_edit(jsrt *rt, wnode *n, const char *cls, int op) {
    int has = dom_has_class(n, cls);
    if (op == 0 && has) return;
    if (op == 1 && !has) return;
    if (op == 2) op = has ? 1 : 0;
    const char *c = dom_attr(n, "class"); if (!c) c = "";
    if (op == 0) {
        const char *r = concat2(rt, c, c[0] ? " " : ""); r = concat2(rt, r, cls);
        dom_set_attr(rt->pg, n, "class", r);
    } else {
        char *r = (char *)JA(rt, (uint32_t)w_len(c) + 2);
        if (!r) return;
        int o = 0, cl = w_len(cls), i = 0;
        while (c[i]) {
            while (w_isspace(c[i])) i++;
            int s = 0; while (c[i + s] && !w_isspace(c[i + s])) s++;
            if (s && !(s == cl && w_neq(c + i, cls, cl))) { if (o) r[o++] = ' '; for (int k = 0; k < s; k++) r[o++] = c[i + k]; }
            i += s;
        }
        r[o] = 0;
        dom_set_attr(rt->pg, n, "class", r);
    }
    dirty(rt);
}

static jsval nodes_array(jsrt *rt, wnode *root, const char *sel, int mode, int first_only) {
    jsobj *a = new_arr(rt);
    if (!a) return UNDEF;
    for (wnode *c = root->first ? root->first : 0; c; ) {
        int ok = 0;
        if (c->kind == 0) {
            if (mode == 0) ok = css_match_simple(c, sel, rt->pg);
            else if (mode == 1) ok = dom_has_class(c, sel);
            else ok = w_eq(sel, "*") || w_ieq(sel, c->name);
        }
        if (ok) { if (first_only) return wrap_node(rt, c); arr_push(rt, a, wrap_node(rt, c)); }
        if (c->first) c = c->first;
        else { while (c && c != root && !c->next) c = c->parent; if (!c || c == root) break; c = c->next; }
    }
    return first_only ? mk_null() : mk_obj(a);
}

static jsval children_array(jsrt *rt, wnode *n, int elems_only) {
    jsobj *a = new_arr(rt);
    if (!a) return UNDEF;
    for (wnode *c = n->first; c; c = c->next) if (!elems_only || c->kind == 0) arr_push(rt, a, wrap_node(rt, c));
    return mk_obj(a);
}

static wnode *elem_sibling(wnode *n, int dir) {
    for (wnode *c = dir > 0 ? n->next : n->prev; c; c = dir > 0 ? c->next : c->prev) if (c->kind == 0) return c;
    return 0;
}

static jsval dom_get(jsrt *rt, wnode *n, const char *name) {
    wpage *pg = rt->pg;
    if (n->kind == 1) {
        if (w_eq(name, "textContent") || w_eq(name, "nodeValue") || w_eq(name, "data")) return mk_str(n->text);
        if (w_eq(name, "nodeType")) return mk_num(3);
        if (w_eq(name, "parentNode") || w_eq(name, "parentElement")) return wrap_node(rt, n->parent);
        return UNDEF;
    }
    if (w_eq(name, "textContent") || w_eq(name, "innerText")) {
        char *b = (char *)JA(rt, 4096); if (!b) return UNDEF;
        dom_text_content(n, b, 4096); return mk_str(b);
    }
    if (w_eq(name, "innerHTML")) { char *b = (char *)JA(rt, 8192); if (!b) return UNDEF; dom_serialize(n, b, 8192); return mk_str(b); }
    if (w_eq(name, "value")) {
        if (n->tag == TAG_SELECT) {
            for (wnode *c = n->first; c; c = c->next) if (c->kind == 0 && c->tag == TAG_OPTION && dom_attr(c, "selected")) {
                const char *v = dom_attr(c, "value"); if (v) return mk_str(v);
                char *b = (char *)JA(rt, 256); if (!b) return UNDEF; dom_text_content(c, b, 256); return mk_str(b);
            }
            wnode *c = n->first; while (c && !(c->kind == 0 && c->tag == TAG_OPTION)) c = c->next;
            if (c) { const char *v = dom_attr(c, "value"); if (v) return mk_str(v); char *b = (char *)JA(rt, 256); if (!b) return UNDEF; dom_text_content(c, b, 256); return mk_str(b); }
            return mk_str("");
        }
        const char *v = dom_attr(n, "value");
        if (!v && n->tag == TAG_TEXTAREA) v = "";
        return mk_str(v ? v : "");
    }
    if (w_eq(name, "id")) { const char *v = dom_attr(n, "id"); return mk_str(v ? v : ""); }
    if (w_eq(name, "className")) { const char *v = dom_attr(n, "class"); return mk_str(v ? v : ""); }
    if (w_eq(name, "tagName") || w_eq(name, "nodeName")) {
        char *b = (char *)JA(rt, 40); if (!b) return UNDEF;
        int i = 0; for (; n->name[i] && i < 38; i++) b[i] = (char)w_uc(n->name[i]);
        return mk_str(b);
    }
    if (w_eq(name, "nodeType")) return mk_num(1);
    if (w_eq(name, "style")) { jsobj *o = new_obj(rt, OC_STYLE); if (!o) return UNDEF; o->node = n; return mk_obj(o); }
    if (w_eq(name, "classList")) { jsobj *o = new_obj(rt, OC_CLASSLIST); if (!o) return UNDEF; o->node = n; return mk_obj(o); }
    if (w_eq(name, "dataset")) { jsobj *o = new_obj(rt, OC_DATASET); if (!o) return UNDEF; o->node = n; return mk_obj(o); }
    if (w_eq(name, "parentNode") || w_eq(name, "parentElement")) return (n->parent && n->parent != pg->root) ? wrap_node(rt, n->parent) : mk_null();
    if (w_eq(name, "children")) return children_array(rt, n, 1);
    if (w_eq(name, "childNodes")) return children_array(rt, n, 0);
    if (w_eq(name, "firstChild")) return wrap_node(rt, n->first);
    if (w_eq(name, "lastChild")) return wrap_node(rt, n->last);
    if (w_eq(name, "firstElementChild")) { wnode *c = n->first; while (c && c->kind) c = c->next; return wrap_node(rt, c); }
    if (w_eq(name, "lastElementChild")) { wnode *c = n->last; while (c && c->kind) c = c->prev; return wrap_node(rt, c); }
    if (w_eq(name, "nextSibling")) return wrap_node(rt, n->next);
    if (w_eq(name, "previousSibling")) return wrap_node(rt, n->prev);
    if (w_eq(name, "nextElementSibling")) return wrap_node(rt, elem_sibling(n, 1));
    if (w_eq(name, "previousElementSibling")) return wrap_node(rt, elem_sibling(n, -1));
    if (w_eq(name, "checked")) return mk_bool(dom_attr(n, "checked") != 0);
    if (w_eq(name, "disabled")) return mk_bool(dom_attr(n, "disabled") != 0);
    if (w_eq(name, "offsetWidth") || w_eq(name, "clientWidth")) return mk_num(n->bw_);
    if (w_eq(name, "offsetHeight") || w_eq(name, "clientHeight")) return mk_num(n->bh_);
    if (w_eq(name, "offsetTop")) return mk_num(n->by);
    if (w_eq(name, "offsetLeft")) return mk_num(n->bx);
    if (w_eq(name, "length") && n->tag == TAG_SELECT) { int c = 0; for (wnode *o = n->first; o; o = o->next) if (o->kind == 0 && o->tag == TAG_OPTION) c++; return mk_num(c); }
    static const char *const attrs[] = { "href", "src", "type", "name", "placeholder", "title", "alt", "action", "target", "rel", 0 };
    for (int i = 0; attrs[i]; i++) if (w_eq(name, attrs[i])) { const char *v = dom_attr(n, name); return mk_str(v ? v : ""); }
    jsval m = method_lookup(rt, "$el", name);
    if (m.t != JT_UNDEF) return m;
    if (n->js) { jsprop *p = find_prop(n->js, name); if (p) return p->v; }
    return UNDEF;
}

static const char *ev_attr_name(const char *prop) {
    if (w_nieq(prop, "on", 2) && ev_from_name(prop + 2)) return prop;
    return 0;
}

static void dom_set(jsrt *rt, wnode *n, const char *name, jsval v) {
    wpage *pg = rt->pg;
    if (n->kind == 1) { if (w_eq(name, "textContent") || w_eq(name, "nodeValue") || w_eq(name, "data")) { n->text = wa_dup(&pg->doc, to_str(rt, v), -1); dirty(rt); } return; }
    const char *s;
    if (w_eq(name, "textContent") || w_eq(name, "innerText")) {
        s = to_str(rt, v);
        dom_clear_children(n);
        wnode *t = dom_new_text(pg, s);
        if (t) dom_append(n, t);
        dirty(rt); return;
    }
    if (w_eq(name, "innerHTML")) {
        s = to_str(rt, v);
        dom_clear_children(n);
        html_parse_fragment(pg, n, s);
        dirty(rt); return;
    }
    if (w_eq(name, "value")) {
        if (n->tag == TAG_SELECT) {
            const char *want = to_str(rt, v);
            for (wnode *c = n->first; c; c = c->next) if (c->kind == 0 && c->tag == TAG_OPTION) {
                const char *ov = dom_attr(c, "value"); char tb[128];
                if (!ov) { dom_text_content(c, tb, sizeof tb); ov = tb; }
                if (w_eq(ov, want)) dom_set_attr(pg, c, "selected", ""); else dom_remove_attr(c, "selected");
            }
        } else { s = to_str(rt, v); dom_set_attr(pg, n, "value", s); n->caret = w_len(s); }
        dirty(rt); return;
    }
    if (w_eq(name, "id")) { dom_set_attr(pg, n, "id", to_str(rt, v)); dirty(rt); return; }
    if (w_eq(name, "className")) { dom_set_attr(pg, n, "class", to_str(rt, v)); dirty(rt); return; }
    if (w_eq(name, "checked") || w_eq(name, "disabled")) { if (truthy(v)) dom_set_attr(pg, n, name, ""); else dom_remove_attr(n, name); dirty(rt); return; }
    static const char *const attrs[] = { "href", "src", "type", "name", "placeholder", "title", "alt", "action", "target", "rel", 0 };
    for (int i = 0; attrs[i]; i++) if (w_eq(name, attrs[i])) { dom_set_attr(pg, n, name, to_str(rt, v)); dirty(rt); return; }
    if (ev_attr_name(name) && v.t == JT_OBJ) {
        int ev = ev_from_name(name + 2);
        add_listener(rt, n, ev, v.u.o);
        dirty(rt); return;
    }
    if (!n->js) wrap_node(rt, n);
    if (n->js) put_prop(rt, n->js, name, v);
}

static jsval get_prop(jsrt *rt, jsval o, const char *name);

static jsval call_val(jsrt *rt, jsval fn, jsval this_, jsval *args, int n);

static jsval get_prop(jsrt *rt, jsval ov, const char *name) {
    switch (ov.t) {
    case JT_UNDEF: case JT_NULL: {
        char m[100]; m[0] = 0;
        w_scat(m, sizeof m, "Cannot read properties of "); w_scat(m, sizeof m, ov.t == JT_NULL ? "null" : "undefined");
        w_scat(m, sizeof m, " (reading '"); w_scat(m, sizeof m, name); w_scat(m, sizeof m, "')");
        return throw_err(rt, "TypeError", m);
    }
    case JT_STR:
        if (w_eq(name, "length")) return mk_num(w_len(ov.u.s));
        return method_lookup(rt, "$str", name);
    case JT_NUM: case JT_FLT: case JT_BOOL: return method_lookup(rt, "$num", name);
    default: break;
    }
    jsobj *o = ov.u.o;
    switch (o->cls) {
    case OC_ARRAY:
        if (w_eq(name, "length")) return mk_num(o->len);
        { jsval m = method_lookup(rt, "$arr", name); if (m.t != JT_UNDEF) return m; }
        break;
    case OC_FUNC: case OC_NATIVE: {
        if (o->cls == OC_FUNC && w_eq(name, "prototype")) {
            if (!o->prototype) o->prototype = new_obj(rt, OC_PLAIN);
            return o->prototype ? mk_obj(o->prototype) : UNDEF;
        }
        for (jsobj *q = o; q; q = q->parent) {
            jsprop *sp = find_prop(q, name); if (sp) return sp->v;
            jsprop *g = find_acc(q, name, 1);
            if (g) return call_val(rt, g->v, ov, 0, 0);
        }
        return method_lookup(rt, "$fn", name); }
    case OC_DOM: return dom_get(rt, o->node, name);
    case OC_DOC: {
        wpage *pg = rt->pg;
        if (w_eq(name, "body")) return wrap_node(rt, pg->body);
        if (w_eq(name, "head")) return wrap_node(rt, pg->head);
        if (w_eq(name, "documentElement")) return wrap_node(rt, pg->html);
        if (w_eq(name, "title")) return mk_str(pg->title ? pg->title : "");
        if (w_eq(name, "location")) return mk_obj(rt->location);
        if (w_eq(name, "readyState")) return mk_str(rt->ready==2 ? "complete" : rt->ready==1 ? "interactive" : "loading");
        if (w_eq(name, "cookie")) return mk_str(rt->cookie ? rt->cookie : "");
        if (w_eq(name, "URL")) return mk_str(pg->url);
        if (w_eq(name, "activeElement")) return pg->focus ? wrap_node(rt, pg->focus) : wrap_node(rt, pg->body);
        { jsval m = method_lookup(rt, "$doc", name); if (m.t != JT_UNDEF) return m; }
        break; }
    case OC_WINDOW: {
        wpage *pg = rt->pg;
        if (w_eq(name, "document")) return mk_obj(rt->document);
        if (w_eq(name, "location")) return mk_obj(rt->location);
        if (w_eq(name, "window") || w_eq(name, "self") || w_eq(name, "globalThis")) return ov;
        if (w_eq(name, "innerWidth")) return mk_num(pg->layout_w);
        if (w_eq(name, "innerHeight")) return mk_num(pg->viewport_h);
        if (w_eq(name, "devicePixelRatio")) return mk_num(1);
        if (w_eq(name, "localStorage") || w_eq(name, "sessionStorage")) return mk_obj(rt->storage);
        { jsval m = method_lookup(rt, "$win", name); if (m.t != JT_UNDEF) return m; }
        jsvar *v = scope_find(rt->global, name);
        return v ? v->v : UNDEF; }
    case OC_STYLE: { jsval m=method_lookup(rt,"$style",name); if (m.t!=JT_UNDEF) return m; const char *s = style_get(rt, o->node, name); return mk_str(s); }
    case OC_DATASET: {
        const char *k = camel_to_kebab(rt, name);
        const char *an = concat2(rt, "data-", k);
        const char *v = dom_attr(o->node, an);
        return v ? mk_str(v) : UNDEF; }
    case OC_CLASSLIST: {
        if (w_eq(name, "length")) { int c = 0; const char *s = dom_attr(o->node, "class"); if (s) { int in = 0; for (; *s; s++) { if (w_isspace(*s)) in = 0; else if (!in) { in = 1; c++; } } } return mk_num(c); }
        return method_lookup(rt, "$cl", name); }
    case OC_STORAGE: {
        jsval m = method_lookup(rt, "$store", name); if (m.t != JT_UNDEF) return m;
        break; }
    case OC_LOCATION:
        if (w_eq(name, "href")) return mk_str(rt->pg->url);
        if (w_eq(name, "hash")) { const char *h = rt->pg->url; int i = w_find(h, "#"); return mk_str(i >= 0 ? h + i : ""); }
        if (w_eq(name, "pathname") || w_eq(name, "search")) return mk_str("");
        { jsval m = method_lookup(rt, "$loc", name); if (m.t != JT_UNDEF) return m; }
        break;
    case OC_EVENT: {
        jsval m = method_lookup(rt, "$ev", name); if (m.t != JT_UNDEF) return m;
        break; }
    case OC_ERROR: break;
    default: break;
    }
    jsprop *p = find_prop(o, name);
    if (p) return p->v;
    for (jsobj *q = o; q; q = q->proto) {
        if (name[0] == '#') { jsprop *pv = find_acc(q, name, 3); if (pv) return pv->v; continue; }
        if (q != o) { p = find_prop(q, name); if (p) return p->v; }
        jsprop *g = find_acc(q, name, 1);
        if (g) return call_val(rt, g->v, ov, 0, 0);
    }
    return UNDEF;
}

static void set_prop(jsrt *rt, jsval ov, const char *name, jsval v) {
    if (ov.t != JT_OBJ) {
        if (ov.t == JT_UNDEF || ov.t == JT_NULL) throw_err(rt, "TypeError", "Cannot set properties of null or undefined");
        return;
    }
    jsobj *o = ov.u.o;
    switch (o->cls) {
    case OC_DOM: dom_set(rt, o->node, name, v); return;
    case OC_DOC:
        if (w_eq(name, "title")) { rt->pg->title = wa_dup(&rt->pg->doc, to_str(rt, v), -1); rt->pg->changed = 1; return; }
        if (w_eq(name, "cookie")) { rt->cookie = wa_dup(&rt->pg->js, to_str(rt, v), -1); return; }
        if (w_nieq(name, "on", 2) && ev_from_name(name + 2) && v.t == JT_OBJ) { add_listener(rt, 0, ev_from_name(name + 2), v.u.o); return; }
        break;
    case OC_WINDOW:
        if (w_nieq(name, "on", 2) && ev_from_name(name + 2) && v.t == JT_OBJ) { add_listener_to(rt, &rt->win_listeners, ev_from_name(name + 2), v.u.o); return; }
        if (w_eq(name, "location")) { w_scopy(rt->pg->nav_url, sizeof rt->pg->nav_url, to_str(rt, v)); rt->pg->nav_pending = 1; return; }
        scope_def(rt, rt->global, wa_dup(&rt->pg->js, name, -1), v);
        return;
    case OC_STYLE: style_set(rt, o->node, name, to_str(rt, v)); return;
    case OC_DATASET: dom_set_attr(rt->pg, o->node, concat2(rt, "data-", camel_to_kebab(rt, name)), to_str(rt, v)); dirty(rt); return;
    case OC_LOCATION:
        if (w_eq(name, "href") || w_eq(name, "hash")) {
            char u[768];
            web_resolve_url(rt->pg->url, w_eq(name, "hash") ? concat2(rt, "#", to_str(rt, v)) : to_str(rt, v), u, sizeof u);
            w_scopy(rt->pg->nav_url, sizeof rt->pg->nav_url, u);
            rt->pg->nav_pending = 1;
        }
        return;
    case OC_STORAGE: put_prop(rt, o, name, mk_str(to_str(rt, v))); return;
    default: break;
    }
    if (o->cls == OC_FUNC && w_eq(name, "prototype")) { if (v.t == JT_OBJ) o->prototype = v.u.o; return; }
    if (name[0] != '#' && !find_prop(o, name)) {
        jsprop *st = 0;
        for (jsobj *q = o; q && !st; q = q->proto) st = find_acc(q, name, 2);
        if (o->cls == OC_FUNC) for (jsobj *q = o->parent; q && !st; q = q->parent) st = find_acc(q, name, 2);
        if (!st && o->cls == OC_FUNC) st = find_acc(o, name, 2);
        if (st) { jsval a1[1]; a1[0] = v; call_val(rt, st->v, ov, a1, 1); return; }
        for (jsobj *q = o; q; q = q->proto) if (find_acc(q, name, 1)) return;
    }
    put_prop(rt, o, name, v);
}

static jsval get_index(jsrt *rt, jsval ov, jsval iv) {
    if (ov.t == JT_OBJ && ov.u.o->cls == OC_ARRAY && iv.t == JT_NUM) {
        jsobj *a = ov.u.o;
        return (iv.u.n >= 0 && iv.u.n < a->len) ? a->arr[iv.u.n] : UNDEF;
    }
    if (ov.t == JT_STR && iv.t == JT_NUM) {
        int l = w_len(ov.u.s);
        if (iv.u.n < 0 || iv.u.n >= l) return UNDEF;
        return mk_str(dup_n(rt, ov.u.s + iv.u.n, 1));
    }
    if (ov.t == JT_OBJ && ov.u.o->cls == OC_ARRAY && iv.t == JT_STR && is_numstr(iv.u.s)) return get_index(rt, ov, mk_num(w_atoi(iv.u.s, 0)));
    return get_prop(rt, ov, to_str(rt, iv));
}

static void set_index(jsrt *rt, jsval ov, jsval iv, jsval v) {
    if (ov.t == JT_OBJ && ov.u.o->cls == OC_ARRAY && (iv.t == JT_NUM || (iv.t == JT_STR && is_numstr(iv.u.s)))) {
        jsobj *a = ov.u.o;
        int i = iv.t == JT_NUM ? iv.u.n : w_atoi(iv.u.s, 0);
        if (i < 0 || i > 100000) { throw_err(rt, "RangeError", "bad array index"); return; }
        while (a->len <= i) arr_push(rt, a, UNDEF);
        a->arr[i] = v;
        return;
    }
    set_prop(rt, ov, to_str(rt, iv), v);
}

enum { C_NORMAL = 0, C_BREAK, C_CONT, C_RET, C_THROW };

static jsval ev(jsrt *rt, jn *n, jscope *sc);
static int ex(jsrt *rt, jn *n, jscope *sc);

#define EVC(var, node) jsval var = ev(rt, (node), sc); if (rt->has_exc) return UNDEF

static const char *type_of(jsval v) {
    switch (v.t) {
    case JT_UNDEF: return "undefined";
    case JT_NULL: return "object";
    case JT_BOOL: return "boolean";
    case JT_NUM: case JT_FLT: return "number";
    case JT_STR: return "string";
    default: return (v.u.o->cls == OC_FUNC || v.u.o->cls == OC_NATIVE) ? "function" : "object";
    }
}

static jsval binop(jsrt *rt, int op, jsval a, jsval b) {
    switch (op) {
    case OP_ADD:
        if (a.t == JT_STR || b.t == JT_STR || a.t == JT_OBJ || b.t == JT_OBJ)
            return mk_str(concat2(rt, to_str(rt, a), to_str(rt, b)));
        if (a.t == JT_NUM && b.t == JT_NUM) { int32_t r; if (!__builtin_add_overflow(a.u.n, b.u.n, &r)) return mk_num(r); }
        return mk_dbl(to_dbl(a) + to_dbl(b));
    case OP_SUB:
        if (a.t == JT_NUM && b.t == JT_NUM) { int32_t r; if (!__builtin_sub_overflow(a.u.n, b.u.n, &r)) return mk_num(r); }
        return mk_dbl(to_dbl(a) - to_dbl(b));
    case OP_MUL:
        if (a.t == JT_NUM && b.t == JT_NUM) { int32_t r; if (!__builtin_mul_overflow(a.u.n, b.u.n, &r) && !(r == 0 && (a.u.n < 0 || b.u.n < 0))) return mk_num(r); }
        return mk_dbl(to_dbl(a) * to_dbl(b));
    case OP_DIV:
        if (a.t == JT_NUM && b.t == JT_NUM && b.u.n != 0 && b.u.n != -1 && a.u.n % b.u.n == 0 && a.u.n != 0) return mk_num(a.u.n / b.u.n);
        return mk_dbl(to_dbl(a) / to_dbl(b));
    case OP_MOD:
        if (a.t == JT_NUM && b.t == JT_NUM && b.u.n != 0 && b.u.n != -1) return mk_num(a.u.n % b.u.n);
        return mk_dbl(d_fmod(to_dbl(a), to_dbl(b)));
    case OP_POW: return mk_dbl(d_pow(to_dbl(a), to_dbl(b)));
    case OP_INSTANCEOF: {
        if (b.t != JT_OBJ || a.t != JT_OBJ) return mk_bool(0);
        jsobj *ao = a.u.o, *bo = b.u.o;
        if (bo->cls == OC_NATIVE) {
            if (bo->nat == NF_ERROR) return mk_bool(ao->cls == OC_ERROR);
            if (bo->nat == NF_ERROR_TYPE || bo->nat == NF_ERROR_RANGE || bo->nat == NF_ERROR_SYNTAX || bo->nat == NF_ERROR_REF) {
                if (ao->cls != OC_ERROR) return mk_bool(0);
                jsprop *np = find_prop(ao, "name");
                const char *want = bo->nat == NF_ERROR_TYPE ? "TypeError" : bo->nat == NF_ERROR_RANGE ? "RangeError" : bo->nat == NF_ERROR_SYNTAX ? "SyntaxError" : "ReferenceError";
                return mk_bool(np && np->v.t == JT_STR && w_eq(np->v.u.s, want));
            }
            if (bo->nat == NF_ARRAY) return mk_bool(ao->cls == OC_ARRAY);
            if (bo->nat == NF_OBJECT) return mk_bool(1);
            return mk_bool(0);
        }
        if (bo->prototype) for (jsobj *q = ao->proto; q; q = q->proto) if (q == bo->prototype) return mk_bool(1);
        return mk_bool(ao->ctor == bo);
    }
    case OP_LT: case OP_GT: case OP_LE: case OP_GE: {
        int c;
        if (a.t == JT_STR && b.t == JT_STR) { const char *x = a.u.s, *y = b.u.s; while (*x && *x == *y) { x++; y++; } c = (unsigned char)*x - (unsigned char)*y; }
        else if (a.t == JT_NUM && b.t == JT_NUM) { int32_t x = a.u.n, y = b.u.n; c = x < y ? -1 : x > y ? 1 : 0; }
        else {
            double x = to_dbl(a), y = to_dbl(b);
            if (x != x || y != y) return mk_bool(0);
            c = x < y ? -1 : x > y ? 1 : 0;
        }
        return mk_bool(op == OP_LT ? c < 0 : op == OP_GT ? c > 0 : op == OP_LE ? c <= 0 : c >= 0);
    }
    case OP_EQ: return mk_bool(loose_eq(rt, a, b));
    case OP_NE: return mk_bool(!loose_eq(rt, a, b));
    case OP_SEQ: return mk_bool(strict_eq(a, b));
    case OP_SNE: return mk_bool(!strict_eq(a, b));
    case OP_BAND: return mk_num(to_num(rt, a) & to_num(rt, b));
    case OP_BOR: return mk_num(to_num(rt, a) | to_num(rt, b));
    case OP_BXOR: return mk_num(to_num(rt, a) ^ to_num(rt, b));
    case OP_SHL: return mk_num((int32_t)((uint32_t)to_num(rt, a) << (to_num(rt, b) & 31)));
    case OP_SHR: return mk_num(to_num(rt, a) >> (to_num(rt, b) & 31));
    case OP_USHR: return mk_num((int32_t)((uint32_t)to_num(rt, a) >> (to_num(rt, b) & 31)));
    case OP_IN: {
        if (b.t == JT_OBJ) {
            const char *k = to_str(rt, a);
            if (b.u.o->cls == OC_ARRAY) return mk_bool(is_numstr(k) && w_atoi(k, 0) < b.u.o->len);
            return mk_bool(find_prop(b.u.o, k) != 0);
        }
        return mk_bool(0);
    }
    }
    return UNDEF;
}

static jsval make_func(jsrt *rt, jn *f, jscope *sc) {
    jsobj *o = new_obj(rt, OC_FUNC);
    if (!o) return UNDEF;
    o->fn = f; o->scope = sc;
    if (f->flag2) { o->arrow = 1; o->bthis = scope_this(sc); }
    return mk_obj(o);
}

static void hoist(jsrt *rt, jn *list, jscope *sc) {
    for (jn *s = list; s; s = s->next)
        if (s->t == N_FUNCDECL && s->a) scope_def(rt, sc, s->s ? s->s : "", make_func(rt, s->a, sc));
}


static void assign_to(jsrt *rt, jn *target, jsval v, jscope *sc);
static void bind_name(jsrt *rt, jscope *sc, int kind, const char *name, jsval v) {
    if (kind == 3) { jn id; id.t = N_ID; id.s = name; assign_to(rt, &id, v, sc); return; }
    if (kind == 0) scope_def(rt, func_scope(sc), name, v); else scope_def(rt, sc, name, v);
}

static void bind_pat(jsrt *rt, jn *pat, jsval v, jscope *sc, int kind) {
    if (rt->has_exc) return;
    if (v.t == JT_UNDEF || v.t == JT_NULL) { throw_err(rt, "TypeError", "Cannot destructure undefined or null"); return; }
    if (pat->t == N_APAT) {
        int i = 0;
        for (jn *el = pat->a; el; el = el->next, i++) {
            if (el->t == N_LIT) continue;
            jsval item;
            if (el->flag) {
                jsobj *ra = new_arr(rt); if (!ra) return;
                if (v.t == JT_OBJ && v.u.o->cls == OC_ARRAY) for (int k = i; k < v.u.o->len; k++) arr_push(rt, ra, v.u.o->arr[k]);
                item = mk_obj(ra);
            }
            else if (v.t == JT_OBJ && v.u.o->cls == OC_ARRAY) item = i < v.u.o->len ? v.u.o->arr[i] : UNDEF;
            else if (v.t == JT_STR) item = i < w_len(v.u.s) ? mk_str(dup_n(rt, v.u.s + i, 1)) : UNDEF;
            else item = UNDEF;
            if (item.t == JT_UNDEF && el->c) { item = ev(rt, el->c, sc); if (rt->has_exc) return; }
            if (el->t == N_APAT || el->t == N_OPAT) bind_pat(rt, el, item, sc, kind);
            else bind_name(rt, sc, kind, el->s, item);
            if (rt->has_exc) return;
        }
    } else {
        const char *used[24]; int nused = 0;
        for (jn *el = pat->a; el; el = el->next) {
            jsval item;
            if (el->flag) {
                jsobj *ro = new_obj(rt, OC_PLAIN); if (!ro) return;
                if (v.t == JT_OBJ && v.u.o->cls != OC_ARRAY)
                    for (jsprop *pp = v.u.o->props; pp; pp = pp->next) {
                        int skip = 0;
                        for (int k = 0; k < nused; k++) if (w_eq(used[k], pp->name)) skip = 1;
                        if (!skip) put_prop(rt, ro, pp->name, pp->v);
                    }
                item = mk_obj(ro);
            } else {
                if (nused < 24) used[nused++] = el->s;
                item = get_prop(rt, v, el->s);
                if (rt->has_exc) return;
                if (item.t == JT_UNDEF && el->c) { item = ev(rt, el->c, sc); if (rt->has_exc) return; }
            }
            if (el->b) bind_pat(rt, el->b, item, sc, kind);
            else bind_name(rt, sc, kind, el->d ? el->d->s : el->s, item);
            if (rt->has_exc) return;
        }
    }
}


static jsobj *scope_home(jscope *sc) {
    for (; sc; sc = sc->parent) if (sc->fobj && sc->fobj->home) return sc->fobj->home;
    return 0;
}

static jsval super_get(jsrt *rt, jscope *sc, const char *name) {
    (void)rt;
    jsobj *home = scope_home(sc);
    if (!home) return UNDEF;
    int is_static = 0;
    for (jscope *q = sc; q; q = q->parent) if (q->fobj && q->fobj->home) { is_static = q->fobj->is_static; break; }
    if (is_static) {
        for (jsobj *q = home->parent; q; q = q->parent) { jsprop *p = find_prop(q, name); if (p) return p->v; }
        return UNDEF;
    }
    for (jsobj *q = home->parent ? home->parent->prototype : 0; q; q = q->proto) { jsprop *p = find_prop(q, name); if (p) return p->v; }
    return UNDEF;
}

static jsval call_user(jsrt *rt, jsobj *fo, jsval this_, jsval *args, int na);

static void run_fields(jsrt *rt, jsobj *F, jsobj *self) {
    if (!F->cdef) return;
    for (jn *m = F->cdef->b; m; m = m->next) {
        if (m->n != 3 || m->flag) continue;
        jscope *fs = new_scope(rt, F->scope, 1); if (!fs) return;
        fs->this_ = mk_obj(self); fs->fobj = F;
        jsval v = m->a ? ev(rt, m->a, fs) : UNDEF;
        if (rt->has_exc) return;
        put_prop(rt, self, m->s, v);
    }
}

static jsval construct(jsrt *rt, jsobj *F, jsobj *self, jsval *args, int na) {
    if (!F->parent) {
        run_fields(rt, F, self);
        if (rt->has_exc) return UNDEF;
        if (F->fn) return call_user(rt, F, mk_obj(self), args, na);
        return UNDEF;
    }
    if (F->fn) return call_user(rt, F, mk_obj(self), args, na);
    jsval r = construct(rt, F->parent, self, args, na);
    if (rt->has_exc) return UNDEF;
    run_fields(rt, F, self);
    return r;
}

static jsval make_class(jsrt *rt, jn *c, jscope *sc) {
    jsobj *parent = 0;
    if (c->a) {
        jsval pv = ev(rt, c->a, sc);
        if (rt->has_exc) return UNDEF;
        if (pv.t != JT_OBJ || pv.u.o->cls != OC_FUNC) return throw_err(rt, "TypeError", "Class extends value is not a constructor");
        parent = pv.u.o;
        if (!parent->prototype) parent->prototype = new_obj(rt, OC_PLAIN);
    }
    jsobj *cls = new_obj(rt, OC_FUNC);
    jsobj *proto = new_obj(rt, OC_PLAIN);
    if (!cls || !proto) return UNDEF;
    cls->scope = sc; cls->prototype = proto; cls->parent = parent; cls->cdef = c; cls->home = cls;
    if (parent) proto->proto = parent->prototype;
    for (jn *m = c->b; m; m = m->next) {
        if (m->n == 4) { cls->fn = m->a; continue; }
        if (m->n == 3) {
            if (m->flag) {
                jscope *fs = new_scope(rt, sc, 1); if (!fs) return UNDEF;
                fs->this_ = mk_obj(cls); fs->fobj = cls;
                jsval v = m->a ? ev(rt, m->a, fs) : UNDEF;
                if (rt->has_exc) return UNDEF;
                put_prop(rt, cls, m->s, v);
            }
            continue;
        }
        jsval fv = make_func(rt, m->a, sc);
        if (rt->has_exc) return UNDEF;
        fv.u.o->home = cls; fv.u.o->is_static = m->flag;
        jsobj *target = m->flag ? cls : proto;
        if (m->n == 1 || m->n == 2) put_accessor(rt, target, m->s, fv, m->n);
        else put_prop(rt, target, m->s, fv);
    }
    return mk_obj(cls);
}

static jsval call_user(jsrt *rt, jsobj *fo, jsval this_, jsval *args, int na) {
    if (!fo->fn) return UNDEF;
    if (rt->depth >= JS_MAX_DEPTH) return throw_err(rt, "RangeError", "Maximum call stack size exceeded");
    jscope *s = new_scope(rt, fo->scope, 1);
    if (!s) return UNDEF;
    s->this_ = fo->arrow ? fo->bthis : this_;
    s->fobj = fo;
    int i = 0;
    for (jn *p = fo->fn->a; p; p = p->next, i++) {
        if (p->flag == 1) {
            jsobj *ra = new_arr(rt); if (!ra) return UNDEF;
            for (int k = i; k < na; k++) arr_push(rt, ra, args[k]);
            if (p->b) { bind_pat(rt, p->b, mk_obj(ra), s, 1); if (rt->has_exc) return UNDEF; }
            else scope_def(rt, s, p->s, mk_obj(ra));
            break;
        }
        jsval v = i < na ? args[i] : UNDEF;
        if (v.t == JT_UNDEF && p->a) { jsval d = ev(rt, p->a, s); if (rt->has_exc) return UNDEF; v = d; }
        if (p->b) { bind_pat(rt, p->b, v, s, 1); if (rt->has_exc) return UNDEF; }
        else scope_def(rt, s, p->s, v);
    }
    rt->depth++;
    jsval r = UNDEF;
    if (fo->fn->flag) r = ev(rt, fo->fn->b, s);
    else {
        hoist(rt, fo->fn->b->a, s);
        int c = ex(rt, fo->fn->b, s);
        if (c == C_RET) { r = rt->retval; rt->retval = UNDEF; }
    }
    rt->depth--;
    return rt->has_exc ? UNDEF : r;
}

static jsval call_native(jsrt *rt, int id, jsval this_, jsval *args, int na);

static jsval call_val(jsrt *rt, jsval fn, jsval this_, jsval *args, int n) {
    if (fn.t != JT_OBJ || (fn.u.o->cls != OC_FUNC && fn.u.o->cls != OC_NATIVE)) return throw_err(rt, "TypeError", "not a function");
    if (++rt->steps > JS_STEP_LIMIT) return throw_err(rt, "Error", "script is taking too long");
    if (fn.u.o->cls == OC_NATIVE) return call_native(rt, fn.u.o->nat, this_, args, n);
    return call_user(rt, fn.u.o, this_, args, n);
}

#define MAX_ARGS 16

static int eval_args(jsrt *rt, jn *list, jscope *sc, jsval *out) {
    int n = 0;
    for (jn *a = list; a; a = a->next) {
        if (a->t == N_SPREAD) {
            jsval v = ev(rt, a->a, sc);
            if (rt->has_exc) return -1;
            if (v.t == JT_OBJ && v.u.o->cls == OC_ARRAY) for (int i = 0; i < v.u.o->len && n < MAX_ARGS; i++) out[n++] = v.u.o->arr[i];
            continue;
        }
        jsval v = ev(rt, a, sc);
        if (rt->has_exc) return -1;
        if (n < MAX_ARGS) out[n++] = v;
    }
    return n;
}

static void assign_to(jsrt *rt, jn *t, jsval v, jscope *sc) {
    if (t->t == N_ID) {
        jsvar *x = scope_find(sc, t->s);
        if (x) {
            x->v = v;
        } else {
            jscope *g = rt->global;
            scope_def(rt, g, t->s, v);
        }
    } else if (t->t == N_MEMBER) {
        jsval o = ev(rt, t->a, sc); if (rt->has_exc) return;
        set_prop(rt, o, t->s, v);
    } else if (t->t == N_INDEX) {
        jsval o = ev(rt, t->a, sc); if (rt->has_exc) return;
        jsval i = ev(rt, t->b, sc); if (rt->has_exc) return;
        set_index(rt, o, i, v);
    }
}

static jsval ev(jsrt *rt, jn *n, jscope *sc) {
    if (!n || rt->has_exc) return UNDEF;
    if (++rt->steps > JS_STEP_LIMIT) return throw_err(rt, "Error", "script is taking too long");
    switch (n->t) {
    case N_NUM: return n->flag ? mk_dbl(n->dv) : mk_num(n->n);
    case N_STR: return mk_str(n->s);
    case N_LIT: return n->n == 0 ? UNDEF : n->n == 1 ? mk_null() : mk_bool(n->n == 2);
    case N_THIS: return scope_this(sc);
    case N_ID: {
        jsvar *v = scope_find(sc, n->s);
        if (v) return v->v;
        if (w_eq(n->s, "window") || w_eq(n->s, "globalThis") || w_eq(n->s, "self")) return mk_obj(rt->window);
        if (w_eq(n->s, "NaN")) return mk_num(0);
        char m[90]; m[0] = 0; w_scat(m, sizeof m, n->s); w_scat(m, sizeof m, " is not defined");
        return throw_err(rt, "ReferenceError", m);
    }
    case N_TMPL: {
        const char *acc = "";
        for (jn *p = n->a; p; p = p->next) {
            jsval v = p->t == N_STR ? mk_str(p->s) : ev(rt, p, sc);
            if (rt->has_exc) return UNDEF;
            acc = concat2(rt, acc, to_str(rt, v));
        }
        return mk_str(acc);
    }
    case N_ARR: {
        jsobj *a = new_arr(rt); if (!a) return UNDEF;
        for (jn *e = n->a; e; e = e->next) {
            if (e->t == N_SPREAD) {
                jsval v = ev(rt, e->a, sc); if (rt->has_exc) return UNDEF;
                if (v.t == JT_OBJ && v.u.o->cls == OC_ARRAY) for (int i = 0; i < v.u.o->len; i++) arr_push(rt, a, v.u.o->arr[i]);
                else if (v.t == JT_STR) for (const char *s = v.u.s; *s; s++) arr_push(rt, a, mk_str(dup_n(rt, s, 1)));
                continue;
            }
            jsval v = ev(rt, e, sc); if (rt->has_exc) return UNDEF;
            arr_push(rt, a, v);
        }
        return mk_obj(a);
    }
    case N_OBJ: {
        jsobj *o = new_obj(rt, OC_PLAIN); if (!o) return UNDEF;
        for (jn *p = n->a; p; p = p->next) {
            jsval v = ev(rt, p->a, sc); if (rt->has_exc) return UNDEF;
            if (p->flag2) { put_accessor(rt, o, p->s, v, p->n); continue; }
            if (p->flag) {
                if (v.t == JT_OBJ && v.u.o->cls != OC_ARRAY) for (jsprop *sp = v.u.o->props; sp; sp = sp->next) put_prop(rt, o, sp->name, sp->v);
                else if (v.t == JT_OBJ) for (int i = 0; i < v.u.o->len; i++) put_prop(rt, o, num_str(rt, i), v.u.o->arr[i]);
                continue;
            }
            put_prop(rt, o, p->s, v);
        }
        return mk_obj(o);
    }
    case N_FUNC: return make_func(rt, n, sc);
    case N_CLASS: return make_class(rt, n, sc);
    case N_MEMBER: { if (n->a->t == N_SUPER) return super_get(rt, sc, n->s); EVC(o, n->a); if ((n->flag || n->flag2) && (o.t == JT_UNDEF || o.t == JT_NULL)) return UNDEF; return get_prop(rt, o, n->s); }
    case N_INDEX: { EVC(o, n->a); if ((n->flag || n->flag2) && (o.t == JT_UNDEF || o.t == JT_NULL)) return UNDEF; EVC(i, n->b); return get_index(rt, o, i); }
    case N_CALL: {
        jsval fn, thisv = UNDEF;
        int super_call = 0;
        if (n->a->t == N_SUPER) {
            jsobj *home = scope_home(sc);
            if (!home || !home->parent) return throw_err(rt, "SyntaxError", "'super' keyword unexpected here");
            fn = mk_obj(home->parent); thisv = scope_this(sc); super_call = 1;
        } else if (n->a->t == N_MEMBER && n->a->a->t == N_SUPER) {
            thisv = scope_this(sc);
            fn = super_get(rt, sc, n->a->s);
            if (fn.t == JT_UNDEF) return throw_err(rt, "TypeError", "super method is not a function");
        } else if (n->a->t == N_MEMBER) {
            EVC(o, n->a->a);
            thisv = o;
            if ((n->a->flag || n->a->flag2 || n->flag2) && (o.t == JT_UNDEF || o.t == JT_NULL)) return UNDEF;
            fn = get_prop(rt, o, n->a->s);
            if (rt->has_exc) return UNDEF;
            if (fn.t == JT_UNDEF && n->flag) return UNDEF;
            if (fn.t == JT_UNDEF) { char m[100]; m[0] = 0; w_scat(m, sizeof m, n->a->s); w_scat(m, sizeof m, " is not a function"); return throw_err(rt, "TypeError", m); }
        } else if (n->a->t == N_INDEX) {
            EVC(o, n->a->a); EVC(i, n->a->b);
            thisv = o; fn = get_index(rt, o, i);
            if (rt->has_exc) return UNDEF;
        } else { fn = ev(rt, n->a, sc); if (rt->has_exc) return UNDEF; if (n->flag && (fn.t == JT_UNDEF || fn.t == JT_NULL)) return UNDEF; if (n->flag2 && fn.t == JT_UNDEF) return UNDEF; }
        jsval args[MAX_ARGS];
        int na = eval_args(rt, n->b, sc, args);
        if (na < 0) return UNDEF;
        if (super_call) {
            jsobj *home = scope_home(sc);
            if (thisv.t != JT_OBJ) return UNDEF;
            construct(rt, home->parent, thisv.u.o, args, na);
            if (rt->has_exc) return UNDEF;
            run_fields(rt, home, thisv.u.o);
            return UNDEF;
        }
        if (fn.t != JT_OBJ || (fn.u.o->cls != OC_FUNC && fn.u.o->cls != OC_NATIVE)) return throw_err(rt, "TypeError", "value is not a function");
        return call_val(rt, fn, thisv, args, na);
    }
    case N_NEW: {
        EVC(fn, n->a);
        jsval args[MAX_ARGS];
        int na = eval_args(rt, n->b, sc, args);
        if (na < 0) return UNDEF;
        if (fn.t == JT_OBJ && fn.u.o->cls == OC_NATIVE) {
            if (fn.u.o->nat == NF_ERROR) return call_native(rt, NF_ERROR, UNDEF, args, na);
            return call_native(rt, fn.u.o->nat, UNDEF, args, na);
        }
        if (fn.t == JT_OBJ && fn.u.o->cls == OC_FUNC) {
            jsobj *F = fn.u.o;
            jsobj *o = new_obj(rt, OC_PLAIN); if (!o) return UNDEF;
            if (!F->prototype) F->prototype = new_obj(rt, OC_PLAIN);
            o->proto = F->prototype; o->ctor = F;
            jsval r = construct(rt, F, o, args, na);
            if (rt->has_exc) return UNDEF;
            return r.t == JT_OBJ ? r : mk_obj(o);
        }
        if (n->a->t == N_ID && w_eq(n->a->s, "Array")) { jsobj *a = new_arr(rt); if (!a) return UNDEF; if (na == 1 && args[0].t == JT_NUM) for (int i = 0; i < args[0].u.n && i < 10000; i++) arr_push(rt, a, UNDEF); else for (int i = 0; i < na; i++) arr_push(rt, a, args[i]); return mk_obj(a); }
        if (n->a->t == N_ID && w_eq(n->a->s, "Object")) { jsobj *o = new_obj(rt, OC_PLAIN); return o ? mk_obj(o) : UNDEF; }
        return throw_err(rt, "TypeError", "not a constructor");
    }
    case N_UNARY: {
        if (n->op == OP_TYPEOF && n->a->t == N_ID && !scope_find(sc, n->a->s) && !w_eq(n->a->s, "window")) return mk_str("undefined");
        EVC(v, n->a);
        switch (n->op) {
        case OP_NEG: if (v.t == JT_NUM && v.u.n != 0 && v.u.n != -2147483647 - 1) return mk_num(-v.u.n); return mk_dbl(-to_dbl(v));
        case OP_POS: return IS_NUM(v) ? v : mk_dbl(to_dbl(v));
        case OP_NOT: return mk_bool(!truthy(v));
        case OP_BNOT: return mk_num(~to_num(rt, v));
        case OP_TYPEOF: return mk_str(type_of(v));
        case OP_VOID: return UNDEF;
        case OP_DELETE: return mk_bool(1);
        }
        return UNDEF;
    }
    case N_UPDATE: {
        EVC(old, n->a);
        jsval ov = IS_NUM(old) ? old : mk_dbl(to_dbl(old));
        jsval nv = binop(rt, n->op == 1 ? OP_ADD : OP_SUB, ov, mk_num(1));
        assign_to(rt, n->a, nv, sc);
        return n->flag ? nv : ov;
    }
    case N_BIN: { EVC(a, n->a); EVC(b, n->b); return binop(rt, n->op, a, b); }
    case N_LOGIC: {
        EVC(a, n->a);
        if (n->op == OP_AND) return truthy(a) ? ev(rt, n->b, sc) : a;
        if (n->op == OP_OR) return truthy(a) ? a : ev(rt, n->b, sc);
        return (a.t == JT_UNDEF || a.t == JT_NULL) ? ev(rt, n->b, sc) : a;
    }
    case N_COND: { EVC(c, n->a); return truthy(c) ? ev(rt, n->b, sc) : ev(rt, n->c, sc); }
    case N_SEQ: { EVC(a, n->a); (void)a; return ev(rt, n->b, sc); }
    case N_ASSIGN: {
        if (n->c) {
            EVC(dv, n->b);
            bind_pat(rt, n->c, dv, sc, 3);
            if (rt->has_exc) return UNDEF;
            return dv;
        }
        jsval v;
        if (n->op == 0) { v = ev(rt, n->b, sc); if (rt->has_exc) return UNDEF; }
        else {
            EVC(cur, n->a);
            if (n->op == OP_AND) { if (!truthy(cur)) return cur; v = ev(rt, n->b, sc); }
            else if (n->op == OP_OR) { if (truthy(cur)) return cur; v = ev(rt, n->b, sc); }
            else if (n->op == OP_NULLISH) { if (cur.t != JT_UNDEF && cur.t != JT_NULL) return cur; v = ev(rt, n->b, sc); }
            else { EVC(rhs, n->b); v = binop(rt, n->op, cur, rhs); }
            if (rt->has_exc) return UNDEF;
        }
        assign_to(rt, n->a, v, sc);
        return v;
    }
    default: break;
    }
    return UNDEF;
}

static int exec_list(jsrt *rt, jn *list, jscope *sc) {
    for (jn *s = list; s; s = s->next) {
        int c = ex(rt, s, sc);
        if (c != C_NORMAL) return c;
    }
    return C_NORMAL;
}

static int loop_body(jsrt *rt, jn *body, jscope *sc, int *brk) {
    int c = ex(rt, body, sc);
    *brk = 0;
    if (c == C_BREAK) { *brk = 1; return C_NORMAL; }
    if (c == C_CONT) return C_NORMAL;
    return c;
}

static int ex(jsrt *rt, jn *n, jscope *sc) {
    if (!n) return C_NORMAL;
    if (rt->has_exc) return C_THROW;
    if (++rt->steps > JS_STEP_LIMIT) { throw_err(rt, "Error", "script is taking too long"); return C_THROW; }
    switch (n->t) {
    case N_EMPTY: case N_FUNCDECL: return C_NORMAL;
    case N_EXPR: ev(rt, n->a, sc); return rt->has_exc ? C_THROW : C_NORMAL;
    case N_VAR:
        for (jn *d = n->a; d; d = d->next) {
            jsval v = d->a ? ev(rt, d->a, sc) : UNDEF;
            if (rt->has_exc) return C_THROW;
            if (d->b) { bind_pat(rt, d->b, v, sc, n->flag); if (rt->has_exc) return C_THROW; continue; }
            if (n->flag == 0) { jscope *fs = func_scope(sc); if (d->a || !scope_find(fs, d->s)) scope_def(rt, fs, d->s, v); }
            else scope_def(rt, sc, d->s, v);
        }
        return C_NORMAL;
    case N_BLOCK: {
        if (!n->flag) return exec_list(rt, n->a, sc);
        jscope *bs = new_scope(rt, sc, 0);
        if (!bs) return C_THROW;
        hoist(rt, n->a, bs);
        return exec_list(rt, n->a, bs);
    }
    case N_IF: {
        jsval c = ev(rt, n->a, sc); if (rt->has_exc) return C_THROW;
        if (truthy(c)) return ex(rt, n->b, sc);
        return n->c ? ex(rt, n->c, sc) : C_NORMAL;
    }
    case N_WHILE: case N_DOWHILE: {
        int first = n->t == N_DOWHILE;
        for (;;) {
            if (!first) { jsval c = ev(rt, n->a, sc); if (rt->has_exc) return C_THROW; if (!truthy(c)) break; }
            first = 0;
            int brk, r = loop_body(rt, n->b, sc, &brk);
            if (r != C_NORMAL) return r;
            if (brk) break;
            if (n->t == N_DOWHILE) { jsval c = ev(rt, n->a, sc); if (rt->has_exc) return C_THROW; if (!truthy(c)) break; first = 1; }
        }
        return C_NORMAL;
    }
    case N_FOR: {
        jscope *ls = new_scope(rt, sc, 0);
        if (!ls) return C_THROW;
        if (n->a) { int r = n->a->t == N_VAR ? ex(rt, n->a, ls) : (ev(rt, n->a, ls), rt->has_exc ? C_THROW : C_NORMAL); if (r != C_NORMAL) return r; }
        for (;;) {
            if (n->b) { jsval c = ev(rt, n->b, ls); if (rt->has_exc) return C_THROW; if (!truthy(c)) break; }
            int per_iter = n->a && n->a->t == N_VAR && n->a->flag == 1;
            jscope *is = per_iter ? new_scope(rt, ls, 0) : ls;
            if (!is) return C_THROW;
            if (per_iter)
                for (jsvar *v = ls->vars; v; v = v->next) scope_def(rt, is, v->name, v->v);
            int brk, r = loop_body(rt, n->d, is, &brk);
            if (per_iter)
                for (jsvar *v = is->vars; v; v = v->next)
                    for (jsvar *q = ls->vars; q; q = q->next) if (w_eq(q->name, v->name)) q->v = v->v;
            if (r != C_NORMAL) return r;
            if (brk) break;
            if (n->c) { ev(rt, n->c, ls); if (rt->has_exc) return C_THROW; }
        }
        return C_NORMAL;
    }
    case N_FORIN: {
        jsval o = ev(rt, n->a, sc); if (rt->has_exc) return C_THROW;
        int by_props = (o.t == JT_OBJ && !n->flag && o.u.o->cls != OC_ARRAY);
        jsprop *pr = by_props ? o.u.o->props : 0;
        int cnt = 0;
        if (o.t == JT_STR) cnt = w_len(o.u.s);
        else if (o.t == JT_OBJ && o.u.o->cls == OC_ARRAY) cnt = o.u.o->len;
        for (int i = 0; ; ) {
            jsval item;
            if (by_props) { if (!pr) break; item = mk_str(pr->name); pr = pr->next; }
            else {
                if (i >= cnt) break;
                if (o.t == JT_STR) item = n->flag ? mk_str(dup_n(rt, o.u.s + i, 1)) : mk_str(num_str(rt, i));
                else item = n->flag ? o.u.o->arr[i] : mk_str(num_str(rt, i));
                i++;
            }
            jscope *is = new_scope(rt, sc, 0);
            if (!is) return C_THROW;
            if (n->c && n->flag2) { bind_pat(rt, n->c, item, is, 1); if (rt->has_exc) return C_THROW; }
            else if (n->flag2) scope_def(rt, is, n->s, item); else { jn id; id.t = N_ID; id.s = n->s; assign_to(rt, &id, item, sc); }
            int brk, r = loop_body(rt, n->b, is, &brk);
            if (r != C_NORMAL) return r;
            if (brk) break;
        }
        return C_NORMAL;
    }
    case N_RET: {
        jsval v = n->a ? ev(rt, n->a, sc) : UNDEF;
        if (rt->has_exc) return C_THROW;
        rt->retval = v;
        return C_RET;
    }
    case N_BREAK: return C_BREAK;
    case N_CONT: return C_CONT;
    case N_THROW: {
        jsval v = ev(rt, n->a, sc); if (rt->has_exc) return C_THROW;
        rt->exc = v; rt->has_exc = 1;
        return C_THROW;
    }
    case N_TRY: {
        int r = ex(rt, n->a, sc);
        if (rt->has_exc && n->b) {
            jsval e = rt->exc; rt->has_exc = 0; rt->exc = UNDEF;
            jscope *cs = new_scope(rt, sc, 0);
            if (!cs) return C_THROW;
            if (n->s) scope_def(rt, cs, n->s, e);
            r = ex(rt, n->b, cs);
        }
        if (n->c) {
            int had = rt->has_exc; jsval e = rt->exc; jsval rv = rt->retval;
            rt->has_exc = 0;
            int fr = ex(rt, n->c, sc);
            if (fr != C_NORMAL) return fr;
            if (had) { rt->has_exc = 1; rt->exc = e; }
            rt->retval = rv;
        }
        return r;
    }
    case N_SWITCH: {
        jsval d = ev(rt, n->a, sc); if (rt->has_exc) return C_THROW;
        jn *match = 0;
        for (jn *c = n->b; c && !match; c = c->next)
            if (c->a) { jsval t = ev(rt, c->a, sc); if (rt->has_exc) return C_THROW; if (strict_eq(d, t)) match = c; }
        if (!match) for (jn *c = n->b; c; c = c->next) if (!c->a) { match = c; break; }
        jscope *ss = new_scope(rt, sc, 0);
        if (!ss) return C_THROW;
        for (jn *c = match; c; c = c->next) {
            int r = exec_list(rt, c->b, ss);
            if (r == C_BREAK) return C_NORMAL;
            if (r != C_NORMAL) return r;
        }
        return C_NORMAL;
    }
    default: break;
    }
    return C_NORMAL;
}

static void log_line(jsrt *rt, int level, jsval *args, int na) {
    char buf[300]; buf[0] = 0;
    for (int i = 0; i < na; i++) {
        if (i) w_scat(buf, sizeof buf, " ");
        w_scat(buf, sizeof buf, to_str(rt, args[i]));
    }
    js_report(rt->pg, level, buf);
}

static void json_str(jsrt *rt, jsval v, char *out, int cap, int depth) {
    if (depth > 6) { w_scat(out, cap, "null"); return; }
    switch (v.t) {
    case JT_UNDEF: w_scat(out, cap, "null"); return;
    case JT_NULL: w_scat(out, cap, "null"); return;
    case JT_BOOL: case JT_NUM: w_scat(out, cap, to_str(rt, v)); return;
    case JT_FLT: if (v.u.d != v.u.d || d_isinf(v.u.d)) w_scat(out, cap, "null"); else w_scat(out, cap, to_str(rt, v)); return;
    case JT_STR: {
        w_scat(out, cap, "\"");
        for (const char *s = v.u.s; *s; s++) { char t[3] = { *s, 0, 0 }; if (*s == '"' || *s == '\\') { t[0] = '\\'; t[1] = *s; } else if (*s == '\n') { t[0] = '\\'; t[1] = 'n'; } w_scat(out, cap, t); }
        w_scat(out, cap, "\""); return; }
    default: break;
    }
    jsobj *o = v.u.o;
    if (o->cls == OC_ARRAY) {
        w_scat(out, cap, "[");
        for (int i = 0; i < o->len; i++) { if (i) w_scat(out, cap, ","); json_str(rt, o->arr[i], out, cap, depth + 1); }
        w_scat(out, cap, "]"); return;
    }
    if (o->cls == OC_FUNC || o->cls == OC_NATIVE) { w_scat(out, cap, "null"); return; }
    w_scat(out, cap, "{");
    int first = 1;
    for (jsprop *p = o->props; p; p = p->next) {
        if (!first) w_scat(out, cap, ",");
        first = 0;
        w_scat(out, cap, "\""); w_scat(out, cap, p->name); w_scat(out, cap, "\":");
        json_str(rt, p->v, out, cap, depth + 1);
    }
    w_scat(out, cap, "}");
}

static int new_timer(jsrt *rt, jsval fn, int ms, int repeat) {
    wpage *pg = rt->pg;
    if (fn.t != JT_OBJ) return 0;
    for (int i = 0; i < WEB_TIMERS; i++) if (!pg->timers[i].used) {
        wtimer *t = &pg->timers[i];
        t->used = 1; t->id = ++pg->next_timer; t->fn = fn.u.o;
        uint32_t now = pg->host && pg->host->now_ms ? pg->host->now_ms(pg->host->user) : 0;
        if (ms < 0) ms = 0;
        t->due = now + (uint32_t)ms; t->every = repeat ? (uint32_t)(ms < 10 ? 10 : ms) : 0;
        return t->id;
    }
    return 0;
}

static jsval s_slice(jsrt *rt, const char *s, int a, int b) {
    int l = w_len(s);
    if (a < 0) a += l; if (b < 0) b += l;
    if (a < 0) a = 0; if (b > l) b = l;
    if (a >= b) return mk_str("");
    return mk_str(dup_n(rt, s + a, b - a));
}

static int s_index(const char *h, const char *n, int from) {
    int hl = w_len(h), nl = w_len(n);
    if (from < 0) from = 0;
    for (int i = from; i + nl <= hl; i++) if (w_neq(h + i, n, nl)) return i;
    return -1;
}

#define ARG(i) ((i) < na ? args[i] : UNDEF)

static int cmp_sort(jsrt *rt, jsval cmp, jsval a, jsval b) {
    if (cmp.t == JT_OBJ) {
        jsval ar[2] = { a, b };
        jsval r = call_val(rt, cmp, UNDEF, ar, 2);
        double rd = to_dbl(r);
        return rd < 0 ? -1 : rd > 0 ? 1 : 0;
    }
    const char *x = to_str(rt, a), *y = to_str(rt, b);
    while (*x && *x == *y) { x++; y++; }
    return (unsigned char)*x - (unsigned char)*y;
}


typedef struct { jsrt *rt; const char *s; int i; int err; int depth; } jp_t;
static jsval jp_value(jp_t *p);
static void jp_ws(jp_t *p) { while (w_isspace(p->s[p->i])) p->i++; }

static const char *jp_str(jp_t *p) {
    p->i++;
    int start = p->i, len = 0;
    while (p->s[p->i] && p->s[p->i] != '"') { if (p->s[p->i] == '\\' && p->s[p->i + 1]) p->i++; p->i++; }
    int end = p->i;
    char *out = (char *)JA(p->rt, (uint32_t)(end - start) + 2);
    if (!out) { p->err = 1; return ""; }
    for (int k = start; k < end; k++) {
        char c = p->s[k];
        if (c == '\\' && k + 1 < end) {
            k++;
            switch (p->s[k]) {
            case 'n': out[len++] = '\n'; break;
            case 't': out[len++] = '\t'; break;
            case 'r': out[len++] = '\r'; break;
            case 'b': out[len++] = '\b'; break;
            case 'f': out[len++] = '\f'; break;
            case 'u': {
                int v = 0, q = 0;
                while (q < 4 && k + 1 < end) {
                    int h = p->s[k + 1], d;
                    if (h >= '0' && h <= '9') d = h - '0'; else if (h >= 'a' && h <= 'f') d = h - 'a' + 10; else if (h >= 'A' && h <= 'F') d = h - 'A' + 10; else break;
                    v = v * 16 + d; k++; q++;
                }
                int r = web_cp_to_1251((uint32_t)v);
                out[len++] = (char)(r < 0 ? '?' : r);
                break; }
            default: out[len++] = p->s[k]; break;
            }
        } else out[len++] = c;
    }
    out[len] = 0;
    if (p->s[p->i] != '"') p->err = 1; else p->i++;
    return out;
}

static jsval jp_value(jp_t *p) {
    if (p->err || ++p->depth > 32) { p->err = 1; p->depth--; return UNDEF; }
    jp_ws(p);
    char c = p->s[p->i];
    jsval r = UNDEF;
    if (c == '{') {
        jsobj *o = new_obj(p->rt, OC_PLAIN);
        if (!o) { p->err = 1; p->depth--; return UNDEF; }
        p->i++; jp_ws(p);
        if (p->s[p->i] == '}') p->i++;
        else for (;;) {
            jp_ws(p);
            if (p->s[p->i] != '"') { p->err = 1; break; }
            const char *k = jp_str(p); jp_ws(p);
            if (p->s[p->i] != ':') { p->err = 1; break; }
            p->i++;
            jsval v = jp_value(p);
            if (p->err) break;
            put_prop(p->rt, o, k, v); jp_ws(p);
            if (p->s[p->i] == ',') { p->i++; continue; }
            if (p->s[p->i] == '}') { p->i++; break; }
            p->err = 1; break;
        }
        r = mk_obj(o);
    } else if (c == '[') {
        jsobj *a = new_arr(p->rt);
        if (!a) { p->err = 1; p->depth--; return UNDEF; }
        p->i++; jp_ws(p);
        if (p->s[p->i] == ']') p->i++;
        else for (;;) {
            jsval v = jp_value(p);
            if (p->err) break;
            arr_push(p->rt, a, v); jp_ws(p);
            if (p->s[p->i] == ',') { p->i++; continue; }
            if (p->s[p->i] == ']') { p->i++; break; }
            p->err = 1; break;
        }
        r = mk_obj(a);
    } else if (c == '"') r = mk_str(jp_str(p));
    else if (w_neq(p->s + p->i, "true", 4)) { p->i += 4; r = mk_bool(1); }
    else if (w_neq(p->s + p->i, "false", 5)) { p->i += 5; r = mk_bool(0); }
    else if (w_neq(p->s + p->i, "null", 4)) { p->i += 4; r = mk_null(); }
    else if (c == '-' || w_isdigit(c)) {
        int used = 0;
        double d = parse_dbl(p->s + p->i, &used);
        if (!used) p->err = 1; else { p->i += used; r = mk_dbl(d); }
    } else p->err = 1;
    p->depth--;
    return r;
}

static jsval call_native(jsrt *rt, int id, jsval this_, jsval *args, int na) {
    wpage *pg = rt->pg;
    switch (id) {
    case NF_MICRO:
        if (ARG(0).t!=JT_OBJ || (ARG(0).u.o->cls!=OC_FUNC && ARG(0).u.o->cls!=OC_NATIVE))
            return throw_err(rt,"TypeError","queueMicrotask needs a function");
        if(rt->micro_len>=128) return throw_err(rt,"RangeError","microtask queue full");
        rt->micro[(rt->micro_head+rt->micro_len++)%128]=ARG(0).u.o;
        return UNDEF;
    case NF_MATCHMEDIA: {
        const char *q=to_str(rt,ARG(0)); jsobj *o=new_obj(rt,OC_PLAIN); if(!o) return UNDEF;
        put_prop(rt,o,"media",mk_str(q)); put_prop(rt,o,"matches",mk_bool(css_media_matches(pg,q)));
        return mk_obj(o); }
    case NF_COMPUTED: {
        if(ARG(0).t!=JT_OBJ || ARG(0).u.o->cls!=OC_DOM) return throw_err(rt,"TypeError","getComputedStyle needs an element");
        wpage_relayout_if_needed(pg,pg->layout_w);
        wnode *n=ARG(0).u.o->node; jsobj *o=new_obj(rt,OC_PLAIN); if(!o) return UNDEF;
        const char *disp[]={"inline","block","none","inline-block","list-item","flex","grid","table","table-row","table-cell","table-row-group"};
        char t[40];
        put_prop(rt,o,"display",mk_str(disp[n->st.display<11?n->st.display:0]));
        w_itoa(n->bw_,t); w_scat(t,sizeof t,"px"); put_prop(rt,o,"width",mk_str(dup_n(rt,t,-1)));
        w_itoa(n->bh_,t); w_scat(t,sizeof t,"px"); put_prop(rt,o,"height",mk_str(dup_n(rt,t,-1)));
        w_itoa(n->st.font_px,t); w_scat(t,sizeof t,"px"); put_prop(rt,o,"fontSize",mk_str(dup_n(rt,t,-1)));
        const char *hex="0123456789abcdef"; t[0]='#'; for(int i=0;i<6;i++) t[i+1]=hex[(n->st.color>>(20-i*4))&15]; t[7]=0;
        put_prop(rt,o,"color",mk_str(dup_n(rt,t,-1)));
        return mk_obj(o); }
    case NF_STYLE_SET: case NF_STYLE_GET: case NF_STYLE_REMOVE: {
        if(this_.t!=JT_OBJ || this_.u.o->cls!=OC_STYLE) return UNDEF;
        const char *name=to_str(rt,ARG(0)); wnode *n=this_.u.o->node;
        if(id==NF_STYLE_GET) return mk_str(style_get(rt,n,name));
        const char *old=id==NF_STYLE_REMOVE?style_get(rt,n,name):"";
        style_set(rt,n,name,id==NF_STYLE_REMOVE?"":to_str(rt,ARG(1)));
        return id==NF_STYLE_REMOVE?mk_str(old):UNDEF; }
    case NF_A_AT: case NF_S_AT: {
        int n=id==NF_A_AT?this_.u.o->len:w_len(this_.u.s), i=to_num(rt,ARG(0));
        if(i<0) i+=n; if(i<0 || i>=n) return UNDEF;
        return id==NF_A_AT?this_.u.o->arr[i]:mk_str(dup_n(rt,this_.u.s+i,1)); }
    case NF_ALERT: if (pg->host && pg->host->alert) pg->host->alert(pg->host->user, to_str(rt, ARG(0))); return UNDEF;
    case NF_CONFIRM: return mk_bool(1);
    case NF_PROMPT: return mk_str("");
    case NF_SETTIMEOUT: return mk_num(new_timer(rt, ARG(0), to_num(rt, ARG(1)), 0));
    case NF_SETINTERVAL: return mk_num(new_timer(rt, ARG(0), to_num(rt, ARG(1)), 1));
    case NF_RAF: return mk_num(new_timer(rt, ARG(0), 16, 0));
    case NF_CLEARTIMER: { int t = to_num(rt, ARG(0)); for (int i = 0; i < WEB_TIMERS; i++) if (pg->timers[i].used && pg->timers[i].id == t) pg->timers[i].used = 0; return UNDEF; }
    case NF_PARSEINT: {
        jsval v = ARG(0); int radix = to_num(rt, ARG(1));
        if (v.t == JT_NUM && radix == 0) return v;
        const char *q = to_str(rt, v);
        while (w_isspace(*q)) q++;
        int neg = 0;
        if (*q == '-') { neg = 1; q++; } else if (*q == '+') q++;
        if ((radix == 0 || radix == 16) && q[0] == '0' && (q[1] == 'x' || q[1] == 'X')) { q += 2; radix = 16; }
        if (radix == 0) radix = 10;
        if (radix < 2 || radix > 36) return mk_dbl(d_nan());
        double acc = 0; int any = 0;
        for (;; q++) {
            int ch = *q, dg;
            if (ch >= '0' && ch <= '9') dg = ch - '0'; else if (ch >= 'a' && ch <= 'z') dg = ch - 'a' + 10; else if (ch >= 'A' && ch <= 'Z') dg = ch - 'A' + 10; else break;
            if (dg >= radix) break;
            acc = acc * radix + dg; any = 1;
        }
        if (!any) return mk_dbl(d_nan());
        return mk_dbl(neg ? -acc : acc); }
    case NF_PARSEFLOAT: { int used = 0; double dv = parse_dbl(to_str(rt, ARG(0)), &used); return mk_dbl(used ? dv : d_nan()); }
    case NF_ISNAN: return mk_bool(d_isnan(to_dbl(ARG(0))));
    case NF_ISFINITE: { double dv = to_dbl(ARG(0)); return mk_bool(!d_isnan(dv) && !d_isinf(dv)); }
    case NF_N_ISINT: { jsval v = ARG(0); if (v.t == JT_NUM) return mk_bool(1); if (v.t == JT_FLT) return mk_bool(!d_isnan(v.u.d) && !d_isinf(v.u.d) && v.u.d == d_trunc(v.u.d)); return mk_bool(0); }
    case NF_N_ISFINITE: { jsval v = ARG(0); if (!IS_NUM(v)) return mk_bool(0); double dv = to_dbl(v); return mk_bool(!d_isnan(dv) && !d_isinf(dv)); }
    case NF_N_ISNAN: { jsval v = ARG(0); return mk_bool(v.t == JT_FLT && d_isnan(v.u.d)); }
    case NF_NUMBER: return na ? mk_dbl(to_dbl(args[0])) : mk_num(0);
    case NF_STRING: return mk_str(to_str(rt, ARG(0)));
    case NF_BOOLEAN: return mk_bool(truthy(ARG(0)));
    case NF_ERROR: case NF_ERROR_TYPE: case NF_ERROR_RANGE: case NF_ERROR_SYNTAX: case NF_ERROR_REF: {
        const char *nm = id == NF_ERROR_TYPE ? "TypeError" : id == NF_ERROR_RANGE ? "RangeError" : id == NF_ERROR_SYNTAX ? "SyntaxError" : id == NF_ERROR_REF ? "ReferenceError" : "Error";
        jsobj *e = new_obj(rt, OC_ERROR); if (!e) return UNDEF;
        put_prop(rt, e, "name", mk_str(nm));
        put_prop(rt, e, "message", mk_str(na ? to_str(rt, args[0]) : ""));
        return mk_obj(e); }
    case NF_ARRAY: {
        jsobj *a = new_arr(rt); if (!a) return UNDEF;
        if (na == 1 && IS_NUM(args[0])) { int cnt = to_num(rt, args[0]); for (int i = 0; i < cnt && i < 10000; i++) arr_push(rt, a, UNDEF); }
        else for (int i = 0; i < na; i++) arr_push(rt, a, args[i]);
        return mk_obj(a); }
    case NF_OBJECT: { if (na && args[0].t == JT_OBJ) return args[0]; jsobj *o = new_obj(rt, OC_PLAIN); return o ? mk_obj(o) : UNDEF; }
    case NF_LOG: log_line(rt, 0, args, na); return UNDEF;
    case NF_ERRLOG: log_line(rt, 1, args, na); return UNDEF;
    case NF_FLOOR: case NF_CEIL: case NF_ROUND: case NF_TRUNC: {
        jsval v = ARG(0);
        if (v.t == JT_NUM) return v;
        double dv = to_dbl(v);
        return mk_dbl(id == NF_FLOOR ? d_floor(dv) : id == NF_CEIL ? d_ceil(dv) : id == NF_ROUND ? d_round(dv) : d_trunc(dv)); }
    case NF_ABS: { double dv = to_dbl(ARG(0)); return mk_dbl(dv < 0 ? -dv : dv); }
    case NF_SIGN: { double dv = to_dbl(ARG(0)); return dv != dv ? mk_dbl(dv) : mk_num(dv < 0 ? -1 : dv > 0); }
    case NF_MAX: case NF_MIN: {
        if (!na) return mk_dbl(id == NF_MAX ? -d_inf() : d_inf());
        double m = to_dbl(args[0]);
        for (int i = 1; i < na; i++) {
            double v = to_dbl(args[i]);
            if (v != v || m != m) m = d_nan();
            else if (id == NF_MAX ? v > m : v < m) m = v;
        }
        return mk_dbl(m); }
    case NF_POW: return mk_dbl(d_pow(to_dbl(ARG(0)), to_dbl(ARG(1))));
    case NF_SQRT: return mk_dbl(d_sqrt(to_dbl(ARG(0))));
    case NF_MLOG: return mk_dbl(d_ln(to_dbl(ARG(0))));
    case NF_LOG2: { double x = to_dbl(ARG(0)); if (x < 0 || x != x) return mk_dbl(d_nan()); if (x == 0) return mk_dbl(-d_inf()); return mk_dbl((double)(ld_ln((long double)x) / 0.693147180559945309417232121458L)); }
    case NF_LOG10: { double x = to_dbl(ARG(0)); if (x < 0 || x != x) return mk_dbl(d_nan()); if (x == 0) return mk_dbl(-d_inf()); return mk_dbl((double)(ld_ln((long double)x) / 2.30258509299404568401799145468L)); }
    case NF_EXP: return mk_dbl(d_exp(to_dbl(ARG(0))));
    case NF_SIN: return mk_dbl(d_sin(to_dbl(ARG(0))));
    case NF_COS: return mk_dbl(d_cos(to_dbl(ARG(0))));
    case NF_TAN: { double x = to_dbl(ARG(0)); return mk_dbl(d_sin(x) / d_cos(x)); }
    case NF_ATAN: return mk_dbl(d_atan2(to_dbl(ARG(0)), 1.0));
    case NF_ATAN2: return mk_dbl(d_atan2(to_dbl(ARG(0)), to_dbl(ARG(1))));
    case NF_ASIN: { double x = to_dbl(ARG(0)); if (x > 1 || x < -1) return mk_dbl(d_nan()); return mk_dbl(d_atan2(x, d_sqrt(1.0 - x * x))); }
    case NF_ACOS: { double x = to_dbl(ARG(0)); if (x > 1 || x < -1) return mk_dbl(d_nan()); return mk_dbl(d_atan2(d_sqrt(1.0 - x * x), x)); }
    case NF_HYPOT: { double sum = 0; for (int i = 0; i < na; i++) { double v = to_dbl(args[i]); sum += v * v; } return mk_dbl(d_sqrt(sum)); }
    case NF_RANDOM: {
        if (!rt->rng) rt->rng = (pg->host && pg->host->now_ms ? pg->host->now_ms(pg->host->user) : 0) * 2654435761u + 12345u;
        rt->rng = rt->rng * 1103515245u + 12345u;
        uint32_t hi = (rt->rng >> 8) & 0xFFFFFFu;
        rt->rng = rt->rng * 1103515245u + 12345u;
        uint32_t lo = (rt->rng >> 8) & 0xFFFFFFu;
        return mk_dbl(((double)hi * 16777216.0 + (double)lo) / 281474976710656.0); }
    case NF_STRINGIFY: { char *b = (char *)JA(rt, 2048); if (!b) return UNDEF; b[0] = 0; json_str(rt, ARG(0), b, 2048, 0); return mk_str(b); }
    case NF_KEYS: case NF_VALUES: {
        jsobj *a = new_arr(rt); jsval o = ARG(0);
        if (!a || o.t != JT_OBJ) return a ? mk_obj(a) : UNDEF;
        if (o.u.o->cls == OC_ARRAY) { for (int i = 0; i < o.u.o->len; i++) arr_push(rt, a, id == NF_KEYS ? mk_str(num_str(rt, i)) : o.u.o->arr[i]); }
        else for (jsprop *p = o.u.o->props; p; p = p->next) arr_push(rt, a, id == NF_KEYS ? mk_str(p->name) : p->v);
        return mk_obj(a); }
    case NF_ISARRAY: return mk_bool(ARG(0).t == JT_OBJ && ARG(0).u.o->cls == OC_ARRAY);
    case NF_JSON_PARSE: {
        jp_t jp; jp.rt = rt; jp.s = to_str(rt, ARG(0)); jp.i = 0; jp.err = 0; jp.depth = 0;
        jsval v = jp_value(&jp); jp_ws(&jp);
        if (jp.err || jp.s[jp.i]) return throw_err(rt, "SyntaxError", "Unexpected token in JSON");
        return v; }
    case NF_O_CREATE: { jsobj *o = new_obj(rt, OC_PLAIN); if (!o) return UNDEF; if (ARG(0).t == JT_OBJ) o->proto = ARG(0).u.o; return mk_obj(o); }
    case NF_O_ENTRIES: {
        jsobj *a = new_arr(rt); jsval o = ARG(0);
        if (!a || o.t != JT_OBJ) return a ? mk_obj(a) : UNDEF;
        if (o.u.o->cls == OC_ARRAY) {
            for (int i = 0; i < o.u.o->len; i++) { jsobj *pr = new_arr(rt); if (!pr) break; arr_push(rt, pr, mk_str(num_str(rt, i))); arr_push(rt, pr, o.u.o->arr[i]); arr_push(rt, a, mk_obj(pr)); }
        } else for (jsprop *pp = o.u.o->props; pp; pp = pp->next) { jsobj *pr = new_arr(rt); if (!pr) break; arr_push(rt, pr, mk_str(pp->name)); arr_push(rt, pr, pp->v); arr_push(rt, a, mk_obj(pr)); }
        return mk_obj(a); }
    case NF_O_ASSIGN: {
        if (ARG(0).t != JT_OBJ) return ARG(0);
        for (int i = 1; i < na; i++)
            if (args[i].t == JT_OBJ && args[i].u.o->cls != OC_ARRAY)
                for (jsprop *pp = args[i].u.o->props; pp; pp = pp->next) put_prop(rt, args[0].u.o, pp->name, pp->v);
        return args[0]; }
    case NF_A_FROM: {
        jsval src = ARG(0), mapfn = ARG(1);
        jsobj *a = new_arr(rt); if (!a) return UNDEF;
        int cnt = 0;
        if (src.t == JT_STR) cnt = w_len(src.u.s);
        else if (src.t == JT_OBJ) {
            if (src.u.o->cls == OC_ARRAY) cnt = src.u.o->len;
            else { jsprop *lp = find_prop(src.u.o, "length"); if (lp) cnt = to_num(rt, lp->v); }
        }
        if (cnt > 10000) cnt = 10000;
        for (int i = 0; i < cnt; i++) {
            jsval e;
            if (src.t == JT_STR) e = mk_str(dup_n(rt, src.u.s + i, 1));
            else if (src.u.o->cls == OC_ARRAY) e = src.u.o->arr[i];
            else { jsprop *ep = find_prop(src.u.o, num_str(rt, i)); e = ep ? ep->v : UNDEF; }
            if (mapfn.t == JT_OBJ) { jsval ar[2] = { e, mk_num(i) }; e = call_val(rt, mapfn, UNDEF, ar, 2); if (rt->has_exc) return UNDEF; }
            arr_push(rt, a, e);
        }
        return mk_obj(a); }
    case NF_FROMCHARCODE: {
        char c[MAX_ARGS + 1]; int cn = 0;
        for (int i = 0; i < na && cn < MAX_ARGS; i++) { int r = web_cp_to_1251((uint32_t)to_num(rt, args[i])); c[cn++] = (char)(r < 0 ? '?' : r); }
        c[cn] = 0; return mk_str(dup_n(rt, c, cn)); }
    case NF_NOW: return mk_dbl((double)(pg->host && pg->host->now_ms ? pg->host->now_ms(pg->host->user) : 0));
    case NF_TOSTRING: {
        if (IS_NUM(this_) && na && ARG(0).t != JT_UNDEF) {
            int rdx = to_num(rt, args[0]);
            if (rdx >= 2 && rdx <= 36 && rdx != 10) return mk_str(dbl_radix(rt, to_dbl(this_), rdx));
        }
        return mk_str(to_str(rt, this_)); }
    case NF_TOFIXED: {
        int dgt = to_num(rt, ARG(0)); if (dgt < 0) dgt = 0; if (dgt > 20) dgt = 20;
        return mk_str(dbl_fixed(rt, to_dbl(this_), dgt)); }
    case NF_S_CHARAT: { const char *s = to_str(rt, this_); int i = to_num(rt, ARG(0)); return (i >= 0 && i < w_len(s)) ? mk_str(dup_n(rt, s + i, 1)) : mk_str(""); }
    case NF_S_CHARCODE: { const char *s = to_str(rt, this_); int i = to_num(rt, ARG(0)); return (i >= 0 && i < w_len(s)) ? mk_num((unsigned char)s[i]) : mk_num(0); }
    case NF_S_INDEXOF: return mk_num(s_index(to_str(rt, this_), to_str(rt, ARG(0)), to_num(rt, ARG(1))));
    case NF_S_LASTINDEXOF: { const char *h = to_str(rt, this_), *n = to_str(rt, ARG(0)); int r = -1, f = -1; while ((f = s_index(h, n, f + 1)) >= 0) r = f; return mk_num(r); }
    case NF_S_INCLUDES: return mk_bool(s_index(to_str(rt, this_), to_str(rt, ARG(0)), 0) >= 0);
    case NF_S_STARTS: { const char *h = to_str(rt, this_), *n = to_str(rt, ARG(0)); return mk_bool(w_neq(h, n, w_len(n))); }
    case NF_S_ENDS: { const char *h = to_str(rt, this_), *n = to_str(rt, ARG(0)); int hl = w_len(h), nl = w_len(n); return mk_bool(nl <= hl && w_eq(h + hl - nl, n)); }
    case NF_S_SLICE: { const char *s = to_str(rt, this_); return s_slice(rt, s, to_num(rt, ARG(0)), ARG(1).t == JT_UNDEF ? w_len(s) : to_num(rt, ARG(1))); }
    case NF_S_SUBSTRING: { const char *s = to_str(rt, this_); int a = to_num(rt, ARG(0)), b = ARG(1).t == JT_UNDEF ? w_len(s) : to_num(rt, ARG(1)); if (a < 0) a = 0; if (b < 0) b = 0; if (a > b) { int t = a; a = b; b = t; } return s_slice(rt, s, a, b); }
    case NF_S_SUBSTR: { const char *s = to_str(rt, this_); int a = to_num(rt, ARG(0)); int l = ARG(1).t == JT_UNDEF ? w_len(s) : to_num(rt, ARG(1)); if (a < 0) a += w_len(s); return s_slice(rt, s, a, a + l); }
    case NF_S_UPPER: case NF_S_LOWER: {
        const char *s = to_str(rt, this_); char *o = wa_dup(&pg->js, s, -1); if (!o) return UNDEF;
        for (int i = 0; o[i]; i++) o[i] = (char)(id == NF_S_UPPER ? w_uc(o[i]) : w_lc(o[i]));
        return mk_str(o); }
    case NF_S_TRIM: { const char *s = to_str(rt, this_); int a = 0, b = w_len(s); while (a < b && w_isspace(s[a])) a++; while (b > a && w_isspace(s[b - 1])) b--; return mk_str(dup_n(rt, s + a, b - a)); }
    case NF_S_SPLIT: {
        const char *s = to_str(rt, this_); jsobj *a = new_arr(rt); if (!a) return UNDEF;
        if (ARG(0).t == JT_UNDEF) { arr_push(rt, a, mk_str(s)); return mk_obj(a); }
        const char *sep = to_str(rt, ARG(0)); int sl = w_len(sep), start = 0, l = w_len(s);
        if (sl == 0) { for (int i = 0; i < l; i++) arr_push(rt, a, mk_str(dup_n(rt, s + i, 1))); return mk_obj(a); }
        for (;;) { int f = s_index(s, sep, start); if (f < 0) { arr_push(rt, a, mk_str(dup_n(rt, s + start, l - start))); break; } arr_push(rt, a, mk_str(dup_n(rt, s + start, f - start))); start = f + sl; }
        return mk_obj(a); }
    case NF_S_REPLACE: case NF_S_REPLACEALL: {
        const char *s = to_str(rt, this_), *f = to_str(rt, ARG(0)), *r = to_str(rt, ARG(1));
        int fl = w_len(f), pos = 0; const char *acc = "";
        if (!fl) return mk_str(s);
        for (;;) {
            int i = s_index(s, f, pos);
            if (i < 0) { acc = concat2(rt, acc, s + pos); break; }
            acc = concat2(rt, acc, dup_n(rt, s + pos, i - pos)); acc = concat2(rt, acc, r);
            pos = i + fl;
            if (id == NF_S_REPLACE) { acc = concat2(rt, acc, s + pos); break; }
        }
        return mk_str(acc); }
    case NF_S_REPEAT: { const char *s = to_str(rt, this_); int n = to_num(rt, ARG(0)); const char *acc = ""; for (int i = 0; i < n && i < 1000; i++) acc = concat2(rt, acc, s); return mk_str(acc); }
    case NF_S_PADSTART: case NF_S_PADEND: {
        const char *s = to_str(rt, this_); int len = to_num(rt, ARG(0)); const char *p = ARG(1).t == JT_UNDEF ? " " : to_str(rt, ARG(1));
        int l = w_len(s), pl = w_len(p); if (!pl || l >= len || len > 500) return mk_str(s);
        char *o = (char *)JA(rt, (uint32_t)len + 1); if (!o) return UNDEF;
        int need = len - l, k = 0;
        if (id == NF_S_PADEND) { for (int i = 0; i < l; i++) o[k++] = s[i]; for (int i = 0; i < need; i++) o[k++] = p[i % pl]; }
        else { for (int i = 0; i < need; i++) o[k++] = p[i % pl]; for (int i = 0; i < l; i++) o[k++] = s[i]; }
        o[k] = 0; return mk_str(o); }
    case NF_S_CONCAT: { const char *acc = to_str(rt, this_); for (int i = 0; i < na; i++) acc = concat2(rt, acc, to_str(rt, args[i])); return mk_str(acc); }
    case NF_A_PUSH: { jsobj *a = this_.u.o; for (int i = 0; i < na; i++) arr_push(rt, a, args[i]); return mk_num(a->len); }
    case NF_A_POP: { jsobj *a = this_.u.o; return a->len ? a->arr[--a->len] : UNDEF; }
    case NF_A_SHIFT: { jsobj *a = this_.u.o; if (!a->len) return UNDEF; jsval v = a->arr[0]; for (int i = 1; i < a->len; i++) a->arr[i - 1] = a->arr[i]; a->len--; return v; }
    case NF_A_UNSHIFT: { jsobj *a = this_.u.o; for (int k = na - 1; k >= 0; k--) { arr_push(rt, a, UNDEF); for (int i = a->len - 1; i > 0; i--) a->arr[i] = a->arr[i - 1]; a->arr[0] = args[k]; } return mk_num(a->len); }
    case NF_A_JOIN: return mk_str(join_arr(rt, this_.u.o, ARG(0).t == JT_UNDEF ? "," : to_str(rt, ARG(0))));
    case NF_A_SLICE: { jsobj *a = this_.u.o, *r = new_arr(rt); if (!r) return UNDEF; int s = to_num(rt, ARG(0)), e = ARG(1).t == JT_UNDEF ? a->len : to_num(rt, ARG(1)); if (s < 0) s += a->len; if (e < 0) e += a->len; if (s < 0) s = 0; if (e > a->len) e = a->len; for (int i = s; i < e; i++) arr_push(rt, r, a->arr[i]); return mk_obj(r); }
    case NF_A_SPLICE: {
        jsobj *a = this_.u.o, *r = new_arr(rt); if (!r) return UNDEF;
        int s = to_num(rt, ARG(0)), dc = na > 1 ? to_num(rt, args[1]) : a->len; if (s < 0) s += a->len; if (s < 0) s = 0; if (s > a->len) s = a->len; if (dc < 0) dc = 0; if (s + dc > a->len) dc = a->len - s;
        for (int i = 0; i < dc; i++) arr_push(rt, r, a->arr[s + i]);
        int ins = na > 2 ? na - 2 : 0;
        jsobj *tmp = new_arr(rt); if (!tmp) return UNDEF;
        for (int i = 0; i < s; i++) arr_push(rt, tmp, a->arr[i]);
        for (int i = 0; i < ins; i++) arr_push(rt, tmp, args[2 + i]);
        for (int i = s + dc; i < a->len; i++) arr_push(rt, tmp, a->arr[i]);
        a->arr = tmp->arr; a->len = tmp->len; a->cap = tmp->cap;
        return mk_obj(r); }
    case NF_A_REVERSE: { jsobj *a = this_.u.o; for (int i = 0, j = a->len - 1; i < j; i++, j--) { jsval t = a->arr[i]; a->arr[i] = a->arr[j]; a->arr[j] = t; } return this_; }
    case NF_A_CONCAT: { jsobj *a = this_.u.o, *r = new_arr(rt); if (!r) return UNDEF; for (int i = 0; i < a->len; i++) arr_push(rt, r, a->arr[i]); for (int k = 0; k < na; k++) { if (args[k].t == JT_OBJ && args[k].u.o->cls == OC_ARRAY) for (int i = 0; i < args[k].u.o->len; i++) arr_push(rt, r, args[k].u.o->arr[i]); else arr_push(rt, r, args[k]); } return mk_obj(r); }
    case NF_A_INDEXOF: case NF_A_INCLUDES: {
        jsobj *a = this_.u.o; jsval want = ARG(0);
        int nan_want = want.t == JT_FLT && want.u.d != want.u.d;
        for (int i = 0; i < a->len; i++) {
            jsval e = a->arr[i];
            if (strict_eq(e, want) || (id == NF_A_INCLUDES && nan_want && e.t == JT_FLT && e.u.d != e.u.d)) return id == NF_A_INDEXOF ? mk_num(i) : mk_bool(1);
        }
        return id == NF_A_INDEXOF ? mk_num(-1) : mk_bool(0); }
    case NF_A_FOREACH: case NF_A_MAP: case NF_A_FILTER: case NF_A_FIND: case NF_A_FINDINDEX: case NF_A_SOME: case NF_A_EVERY: {
        jsobj *a = this_.u.o; jsobj *r = (id == NF_A_MAP || id == NF_A_FILTER) ? new_arr(rt) : 0;
        for (int i = 0; i < a->len; i++) {
            jsval cb[3] = { a->arr[i], mk_num(i), this_ };
            jsval v = call_val(rt, ARG(0), UNDEF, cb, 3);
            if (rt->has_exc) return UNDEF;
            if (id == NF_A_MAP) arr_push(rt, r, v);
            else if (id == NF_A_FILTER) { if (truthy(v)) arr_push(rt, r, a->arr[i]); }
            else if (id == NF_A_FIND) { if (truthy(v)) return a->arr[i]; }
            else if (id == NF_A_FINDINDEX) { if (truthy(v)) return mk_num(i); }
            else if (id == NF_A_SOME) { if (truthy(v)) return mk_bool(1); }
            else if (id == NF_A_EVERY) { if (!truthy(v)) return mk_bool(0); }
        }
        if (r) return mk_obj(r);
        if (id == NF_A_FINDINDEX) return mk_num(-1);
        if (id == NF_A_SOME) return mk_bool(0);
        if (id == NF_A_EVERY) return mk_bool(1);
        return UNDEF; }
    case NF_A_REDUCE: {
        jsobj *a = this_.u.o; int i = 0; jsval acc;
        if (na > 1) acc = args[1]; else { if (!a->len) return throw_err(rt, "TypeError", "reduce of empty array"); acc = a->arr[0]; i = 1; }
        for (; i < a->len; i++) { jsval cb[4] = { acc, a->arr[i], mk_num(i), this_ }; acc = call_val(rt, ARG(0), UNDEF, cb, 4); if (rt->has_exc) return UNDEF; }
        return acc; }
    case NF_A_SORT: {
        jsobj *a = this_.u.o;
        for (int i = 1; i < a->len; i++) {
            jsval k = a->arr[i]; int j = i - 1;
            while (j >= 0) { int c = cmp_sort(rt, ARG(0), a->arr[j], k); if (rt->has_exc) return UNDEF; if (c <= 0) break; a->arr[j + 1] = a->arr[j]; j--; }
            a->arr[j + 1] = k;
        }
        return this_; }
    case NF_E_APPEND: { if (this_.t != JT_OBJ || this_.u.o->cls != OC_DOM) return UNDEF;
        for (int i = 0; i < na; i++) { wnode *c = 0; if (args[i].t == JT_OBJ && args[i].u.o->cls == OC_DOM) c = args[i].u.o->node; else if (args[i].t == JT_STR) c = dom_new_text(pg, args[i].u.s); if (c) dom_append(this_.u.o->node, c); }
        dirty(rt); return ARG(0); }
    case NF_E_INSERTBEFORE: { if (this_.t != JT_OBJ || this_.u.o->cls!=OC_DOM || ARG(0).t != JT_OBJ || ARG(0).u.o->cls!=OC_DOM) return UNDEF; wnode *p = this_.u.o->node, *c = args[0].u.o->node, *ref = (ARG(1).t == JT_OBJ && ARG(1).u.o->cls==OC_DOM) ? args[1].u.o->node : 0;
        if (c==ref) return ARG(0); for(wnode *a=p;a;a=a->parent) if(a==c) return throw_err(rt,"HierarchyRequestError","cyclic DOM");
        dom_remove(c); if (!ref || ref->parent != p) dom_append(p, c); else { c->parent = p; c->next = ref; c->prev = ref->prev; if (ref->prev) ref->prev->next = c; else p->first = c; ref->prev = c; }
        dirty(rt); return args[0]; }
    case NF_E_REMOVECHILD: { if (ARG(0).t == JT_OBJ && args[0].u.o->cls == OC_DOM) dom_remove(args[0].u.o->node); dirty(rt); return ARG(0); }
    case NF_E_REMOVE: { if (this_.t == JT_OBJ && this_.u.o->cls == OC_DOM) dom_remove(this_.u.o->node); dirty(rt); return UNDEF; }
    case NF_E_SETATTR: { if (this_.t == JT_OBJ && this_.u.o->cls == OC_DOM) { dom_set_attr(pg, this_.u.o->node, to_str(rt, ARG(0)), to_str(rt, ARG(1))); dirty(rt); } return UNDEF; }
    case NF_E_GETATTR: { if (this_.t == JT_OBJ && this_.u.o->cls == OC_DOM) { const char *v = dom_attr(this_.u.o->node, to_str(rt, ARG(0))); return v ? mk_str(v) : mk_null(); } return mk_null(); }
    case NF_E_RMATTR: { if (this_.t == JT_OBJ && this_.u.o->cls == OC_DOM) { dom_remove_attr(this_.u.o->node, to_str(rt, ARG(0))); dirty(rt); } return UNDEF; }
    case NF_E_HASATTR: return mk_bool(this_.t == JT_OBJ && this_.u.o->cls == OC_DOM && dom_attr(this_.u.o->node, to_str(rt, ARG(0))) != 0);
    case NF_E_ADDLISTENER: {
        int ev_ = ev_from_name(to_str(rt, ARG(0)));
        if (!ev_ || ARG(1).t != JT_OBJ) return UNDEF;
        wnode *n = (this_.t == JT_OBJ && this_.u.o->cls == OC_DOM) ? this_.u.o->node : 0;
        if (this_.t==JT_OBJ && this_.u.o->cls==OC_WINDOW) add_listener_to(rt,&rt->win_listeners,ev_,args[1].u.o);
        else add_listener(rt, n, ev_, args[1].u.o);
        dirty(rt); return UNDEF; }
    case NF_E_RMLISTENER: {
        if(this_.t!=JT_OBJ || ARG(1).t!=JT_OBJ) return UNDEF;
        int ev_=ev_from_name(to_str(rt,ARG(0))); jsobj *o=this_.u.o;
        wlistener **pp=o->cls==OC_DOM?&o->node->listeners:o->cls==OC_WINDOW?&rt->win_listeners:&rt->doc_listeners;
        while(*pp) { if((*pp)->type==ev_ && (*pp)->fn==ARG(1).u.o) { *pp=(*pp)->next; break; } pp=&(*pp)->next; }
        return UNDEF; }
    case NF_E_QS: case NF_E_QSA: case NF_E_BYCLASS: case NF_E_BYTAG: {
        wnode *root = (this_.t == JT_OBJ && this_.u.o->cls == OC_DOM) ? this_.u.o->node : pg->body;
        if (this_.t == JT_OBJ && this_.u.o->cls == OC_DOC) root = pg->root;
        const char *sel = to_str(rt, ARG(0));
        return nodes_array(rt, root, sel, id == NF_E_BYCLASS ? 1 : id == NF_E_BYTAG ? 2 : 0, id == NF_E_QS); }
    case NF_E_FOCUS: { if (this_.t == JT_OBJ && this_.u.o->cls == OC_DOM) { pg->focus = this_.u.o->node; pg->focus->caret = w_len(dom_attr(pg->focus, "value") ? dom_attr(pg->focus, "value") : ""); dirty(rt); } return UNDEF; }
    case NF_E_BLUR: { pg->focus = 0; dirty(rt); return UNDEF; }
    case NF_E_CLICK: { if (this_.t == JT_OBJ && this_.u.o->cls == OC_DOM) js_run_handlers(pg, this_.u.o->node, WEV_CLICK, 0); return UNDEF; }
    case NF_E_CONTAINS: { if (this_.t != JT_OBJ || ARG(0).t != JT_OBJ) return mk_bool(0); for (wnode *c = args[0].u.o->node; c; c = c->parent) if (c == this_.u.o->node) return mk_bool(1); return mk_bool(0); }
    case NF_E_NOOP: return UNDEF;
    case NF_E_MATCHES: { if (this_.t != JT_OBJ || this_.u.o->cls != OC_DOM) return mk_bool(0); return mk_bool(css_match_simple(this_.u.o->node, to_str(rt, ARG(0)), pg)); }
    case NF_E_CLOSEST: {
        if (this_.t != JT_OBJ || this_.u.o->cls != OC_DOM) return mk_null();
        const char *sel = to_str(rt, ARG(0));
        for (wnode *c = this_.u.o->node; c; c = c->parent) if (c->kind == 0 && css_match_simple(c, sel, pg)) return wrap_node(rt, c);
        return mk_null(); }
    case NF_E_RECT: {
        jsobj *r = new_obj(rt, OC_PLAIN); if (!r) return UNDEF;
        wnode *nn = (this_.t == JT_OBJ && this_.u.o->cls == OC_DOM) ? this_.u.o->node : 0;
        int x = nn ? nn->bx : 0, y = nn ? nn->by : 0, w = nn ? nn->bw_ : 0, h = nn ? nn->bh_ : 0;
        put_prop(rt, r, "x", mk_num(x)); put_prop(rt, r, "y", mk_num(y));
        put_prop(rt, r, "left", mk_num(x)); put_prop(rt, r, "top", mk_num(y));
        put_prop(rt, r, "width", mk_num(w)); put_prop(rt, r, "height", mk_num(h));
        put_prop(rt, r, "right", mk_num(x + w)); put_prop(rt, r, "bottom", mk_num(y + h));
        return mk_obj(r); }
    case NF_D_BYID: { wnode *n = wpage_by_id(pg, to_str(rt, ARG(0))); return n ? wrap_node(rt, n) : mk_null(); }
    case NF_D_CREATE: { wnode *n = dom_new_elem(pg, to_str(rt, ARG(0))); return n ? wrap_node(rt, n) : UNDEF; }
    case NF_D_CREATETEXT: { wnode *n = dom_new_text(pg, to_str(rt, ARG(0))); return n ? wrap_node(rt, n) : UNDEF; }
    case NF_D_WRITE: { html_parse_fragment(pg, pg->body, to_str(rt, ARG(0))); dirty(rt); return UNDEF; }
    case NF_CL_ADD: case NF_CL_REMOVE: case NF_CL_TOGGLE: {
        if (this_.t != JT_OBJ) return UNDEF;
        for (int i = 0; i < na; i++) class_edit(rt, this_.u.o->node, to_str(rt, args[i]), id == NF_CL_ADD ? 0 : id == NF_CL_REMOVE ? 1 : 2);
        return id == NF_CL_TOGGLE ? mk_bool(dom_has_class(this_.u.o->node, to_str(rt, ARG(0)))) : UNDEF; }
    case NF_CL_CONTAINS: return mk_bool(this_.t == JT_OBJ && dom_has_class(this_.u.o->node, to_str(rt, ARG(0))));
    case NF_EV_PREVENT: rt->prevented = 1; if(this_.t==JT_OBJ) put_prop(rt,this_.u.o,"defaultPrevented",mk_bool(1)); return UNDEF;
    case NF_EV_STOP: rt->stopped = 1; return UNDEF;
    case NF_ST_GET: { jsprop *p = this_.t == JT_OBJ ? find_prop(this_.u.o, to_str(rt, ARG(0))) : 0; return p ? p->v : mk_null(); }
    case NF_ST_SET: if (this_.t == JT_OBJ) put_prop(rt, this_.u.o, to_str(rt, ARG(0)), mk_str(to_str(rt, ARG(1)))); return UNDEF;
    case NF_ST_REMOVE: if (this_.t == JT_OBJ) { jsprop *p = find_prop(this_.u.o, to_str(rt, ARG(0))); if (p) p->v = mk_null(); } return UNDEF;
    case NF_ST_CLEAR: if (this_.t == JT_OBJ) this_.u.o->props = 0; return UNDEF;
    case NF_LOC_RELOAD: w_scopy(pg->nav_url, sizeof pg->nav_url, pg->url); pg->nav_pending = 1; return UNDEF;
    case NF_LOC_ASSIGN: { char u[768]; web_resolve_url(pg->url, to_str(rt, ARG(0)), u, sizeof u); w_scopy(pg->nav_url, sizeof pg->nav_url, u); pg->nav_pending = 1; return UNDEF; }
    case NF_FN_CALL: { jsval a2[MAX_ARGS]; int k = na > 1 ? na - 1 : 0; for (int i = 0; i < k; i++) a2[i] = args[i + 1]; return call_val(rt, this_, ARG(0), a2, k); }
    case NF_FN_APPLY: { jsval a2[MAX_ARGS]; int k = 0; if (ARG(1).t == JT_OBJ && args[1].u.o->cls == OC_ARRAY) for (; k < args[1].u.o->len && k < MAX_ARGS; k++) a2[k] = args[1].u.o->arr[k]; return call_val(rt, this_, ARG(0), a2, k); }
    }
    return UNDEF;
}

void js_report(wpage *pg, int level, const char *msg) {
    if (level) pg->js_errors++;
    if (pg->host && pg->host->log) pg->host->log(pg->host->user, level, msg);
}

static void report_exc(jsrt *rt, const char *where) {
    char m[260]; m[0] = 0;
    w_scat(m, sizeof m, "Uncaught ");
    w_scat(m, sizeof m, to_str(rt, rt->exc));
    if (where && where[0]) { w_scat(m, sizeof m, "  ["); w_scat(m, sizeof m, where); w_scat(m, sizeof m, "]"); }
    js_report(rt->pg, 1, m);
    rt->has_exc = 0; rt->exc = UNDEF;
}

static const char promise_bootstrap[] =
    "(function(){\n"
    "function Promise(executor) {\n"
    "  if(typeof executor !== \"function\") throw new TypeError(\"Promise executor\");\n"
    "  var state=0, value, jobs=[], self=this, locked=false;\n"
    "  function finish(s,v) {\n"
    "    if(state) return;\n"
    "    state=s; value=v;\n"
    "    var list=jobs; jobs=[];\n"
    "    list.forEach(function(job){queueMicrotask(job);});\n"
    "  }\n"
    "  function adopt(v) {\n"
    "    if(v===self){finish(2,new TypeError(\"Promise cycle\"));return;}\n"
    "    if(v!==null && (typeof v===\"object\" || typeof v===\"function\")) {\n"
    "      try {\n"
    "        var then=v.then;\n"
    "        if(typeof then===\"function\"){\n"
    "          queueMicrotask(function(){\n"
    "            var once=false;\n"
    "            try{then.call(v,function(x){if(!once){once=true;adopt(x);}},function(e){if(!once){once=true;finish(2,e);}});}\n"
    "            catch(e){if(!once){once=true;finish(2,e);}}\n"
    "          });return;\n"
    "        }\n"
    "      } catch(e){finish(2,e);return;}\n"
    "    }\n"
    "    finish(1,v);\n"
    "  }\n"
    "  function resolve(v){if(!locked){locked=true;adopt(v);}}\n"
    "  function reject(v){if(!locked){locked=true;finish(2,v);}}\n"
    "  this.then=function(ok,bad){\n"
    "    return new Promise(function(res,rej){\n"
    "      function job(){\n"
    "        try{\n"
    "          var fn=state===1?ok:bad;\n"
    "          if(typeof fn===\"function\")res(fn(value));\n"
    "          else if(state===1)res(value);\n"
    "          else rej(value);\n"
    "        }catch(e){rej(e);}\n"
    "      }\n"
    "      if(state)queueMicrotask(job);else jobs.push(job);\n"
    "    });\n"
    "  };\n"
    "  this.catch=function(bad){return self.then(undefined,bad);};\n"
    "  this.finally=function(fn){if(typeof fn!==\"function\")return self.then(fn,fn);return self.then(function(v){return Promise.resolve(fn()).then(function(){return v;});},function(e){return Promise.resolve(fn()).then(function(){throw e;});});};\n"
    "  try{executor(resolve,reject);}catch(e){reject(e);}\n"
    "}\n"
    "Promise.resolve=function(v){return new Promise(function(res){res(v);});};\n"
    "Promise.reject=function(v){return new Promise(function(res,rej){rej(v);});};\n"
    "Promise.all=function(list){return new Promise(function(res,rej){var out=[],left=list.length;if(!left){res(out);return;}list.forEach(function(v,i){Promise.resolve(v).then(function(x){out[i]=x;left--;if(!left)res(out);},rej);});});};\n"
    "Promise.race=function(list){return new Promise(function(res,rej){list.forEach(function(v){Promise.resolve(v).then(res,rej);});});};\n"
    "window.Promise=Promise;\n"
    "})();\n";

void js_init(wpage *pg) {
    if (web_fpu_init) web_fpu_init();
    jsrt *rt = (jsrt *)web_raw_alloc(sizeof(jsrt));
    if (!rt) return;
    uint8_t *b = (uint8_t *)rt;
    for (unsigned i = 0; i < sizeof *rt; i++) b[i] = 0;
    rt->pg = pg; pg->rt = (struct jsrt *)rt;
    rt->rng = 12345u;
    rt->global = new_scope(rt, 0, 1);
    rt->window = new_obj(rt, OC_WINDOW);
    rt->document = new_obj(rt, OC_DOC);
    rt->location = new_obj(rt, OC_LOCATION);
    rt->storage = new_obj(rt, OC_STORAGE);
    if (!rt->global || !rt->window || !rt->document || !rt->location || !rt->storage) return;
    rt->global->this_ = mk_obj(rt->window);
    scope_def(rt, rt->global, "window", mk_obj(rt->window));
    scope_def(rt, rt->global, "self", mk_obj(rt->window));
    scope_def(rt, rt->global, "globalThis", mk_obj(rt->window));
    scope_def(rt, rt->global, "document", mk_obj(rt->document));
    scope_def(rt, rt->global, "location", mk_obj(rt->location));
    scope_def(rt, rt->global, "localStorage", mk_obj(rt->storage));
    scope_def(rt, rt->global, "sessionStorage", mk_obj(rt->storage));
    scope_def(rt, rt->global, "Infinity", mk_dbl(d_inf()));
    scope_def(rt, rt->global, "NaN", mk_dbl(d_nan()));
    { jsobj *nv = new_obj(rt, OC_PLAIN);
      if (nv) {
        put_prop(rt, nv, "userAgent", mk_str("Mozilla/5.0 (MerdenOS) MerdenBrowser/1.0"));
        put_prop(rt, nv, "language", mk_str("en-US"));
        put_prop(rt, nv, "platform", mk_str("MerdenOS"));
        put_prop(rt, nv, "onLine", mk_bool(1));
        scope_def(rt, rt->global, "navigator", mk_obj(nv));
      } }
    for (int i = 0; natdefs[i].ns; i++) {
        const natdef_t *d = &natdefs[i];
        if (d->ns[0] == '$') continue;
        jsobj *f = native_obj(rt, d->id);
        if (!f) continue;
        if (!d->ns[0]) { scope_def(rt, rt->global, d->name, mk_obj(f)); continue; }
        jsvar *v = scope_find(rt->global, d->ns);
        jsobj *ns;
        if (!v) {
            ns = new_obj(rt, OC_PLAIN);
            if (!ns) continue;
            scope_def(rt, rt->global, d->ns, mk_obj(ns));
        } else if (v->v.t == JT_OBJ) ns = v->v.u.o;
        else continue;
        put_prop(rt, ns, d->name, mk_obj(f));
    }
    { jsvar *mv = scope_find(rt->global, "Math");
      if (mv && mv->v.t == JT_OBJ) {
        jsobj *m = mv->v.u.o;
        put_prop(rt, m, "PI", mk_dbl(3.14159265358979323846));
        put_prop(rt, m, "E", mk_dbl(2.7182818284590452354));
        put_prop(rt, m, "LN2", mk_dbl(0.693147180559945309417));
        put_prop(rt, m, "LN10", mk_dbl(2.30258509299404568402));
        put_prop(rt, m, "SQRT2", mk_dbl(1.41421356237309504880));
        put_prop(rt, m, "LOG2E", mk_dbl(1.44269504088896340736));
        put_prop(rt, m, "LOG10E", mk_dbl(0.434294481903251827651));
      } }
    { jsvar *nv = scope_find(rt->global, "Number");
      if (nv && nv->v.t == JT_OBJ) {
        jsobj *n = nv->v.u.o;
        put_prop(rt, n, "MAX_SAFE_INTEGER", mk_dbl(9007199254740991.0));
        put_prop(rt, n, "MIN_SAFE_INTEGER", mk_dbl(-9007199254740991.0));
        put_prop(rt, n, "EPSILON", mk_dbl(2.220446049250313e-16));
        put_prop(rt, n, "MAX_VALUE", mk_dbl(1.7976931348623157e308));
        put_prop(rt, n, "POSITIVE_INFINITY", mk_dbl(d_inf()));
        put_prop(rt, n, "NEGATIVE_INFINITY", mk_dbl(-d_inf()));
        put_prop(rt, n, "NaN", mk_dbl(d_nan()));
      } }
    js_run_script(pg,promise_bootstrap,"Promise bootstrap");
}

void js_free(wpage *pg) {
    if (pg->rt) { web_raw_free(pg->rt); pg->rt = 0; }
}

static void drain_micro(jsrt *rt) {
    if(rt->draining) return;
    rt->draining=1;
    for(int i=0;i<256 && rt->micro_len;i++) {
        jsobj *fn=rt->micro[rt->micro_head]; rt->micro_head=(rt->micro_head+1)%128; rt->micro_len--;
        rt->steps=rt->depth=rt->has_exc=0;
        call_val(rt,mk_obj(fn),UNDEF,0,0);
        if(rt->has_exc) report_exc(rt,"microtask");
    }
    rt->draining=0;
}

void js_run_script(wpage *pg, const char *src, const char *where) {
    jsrt *rt = RT(pg);
    if (!rt || !rt->global) return;
    char err[100];
    rt->steps = 0; rt->depth = 0; rt->has_exc = 0;
    jn *prog = parse_program(rt, src, err, sizeof err);
    if (!prog) { char m[160]; m[0] = 0; w_scat(m, sizeof m, err); if (where) { w_scat(m, sizeof m, "  ["); w_scat(m, sizeof m, where); w_scat(m, sizeof m, "]"); } js_report(pg, 1, m); return; }
    hoist(rt, prog->a, rt->global);
    exec_list(rt, prog->a, rt->global);
    if (rt->has_exc) report_exc(rt, where);
    drain_micro(rt);
    dirty(rt);
}

static jsval make_event(jsrt *rt, wnode *target, int ev_, int key) {
    jsobj *e = new_obj(rt, OC_EVENT);
    if (!e) return UNDEF;
    const char *tn = ev_ == WEV_CLICK ? "click" : ev_ == WEV_INPUT ? "input" : ev_ == WEV_CHANGE ? "change" : ev_ == WEV_KEYDOWN ? "keydown" :
                     ev_ == WEV_SUBMIT ? "submit" : ev_ == WEV_LOAD ? "load" : ev_ == WEV_DOMREADY ? "DOMContentLoaded" : ev_ == WEV_FOCUS ? "focus" : "blur";
    put_prop(rt, e, "type", mk_str(tn));
    put_prop(rt, e, "target", target ? wrap_node(rt, target) : mk_null());
    put_prop(rt,e,"defaultPrevented",mk_bool(0));
    if (ev_ == WEV_KEYDOWN || ev_ == WEV_INPUT) {
        const char *k;
        switch (key) {
        case 0x100: k = "Backspace"; break; case 0x101: k = "Enter"; break; case 0x102: k = "Tab"; break; case 0x103: k = "Escape"; break;
        case 0x105: k = "ArrowUp"; break; case 0x106: k = "ArrowDown"; break; case 0x107: k = "ArrowLeft"; break; case 0x108: k = "ArrowRight"; break;
        case 0x109: k = "Home"; break; case 0x10A: k = "End"; break; case 0x10B: k = "Delete"; break;
        default: { char c[2] = { (char)key, 0 }; k = key >= 32 && key < 256 ? dup_n(rt, c, 1) : ""; }
        }
        put_prop(rt, e, "key", mk_str(k));
        put_prop(rt, e, "keyCode", mk_num(key));
    }
    return mk_obj(e);
}

static void run_one(jsrt *rt, jsval fn, jsval this_, jsval evo) {
    if(evo.t==JT_OBJ) put_prop(rt,evo.u.o,"currentTarget",this_);
    call_val(rt, fn, this_, &evo, 1);
    if (rt->has_exc) report_exc(rt, "event");
}

static void run_attr_handler(jsrt *rt, wnode *n, int ev_, jsval evo) {
    const char *src = dom_attr(n, ev_attr(ev_));
    if (!src || !src[0]) return;
    char err[100];
    jn *prog = parse_program(rt, src, err, sizeof err);
    if (!prog) { js_report(rt->pg, 1, err); return; }
    jscope *s = new_scope(rt, rt->global, 1);
    if (!s) return;
    s->this_ = wrap_node(rt, n);
    scope_def(rt, s, "event", evo);
    hoist(rt, prog->a, s);
    exec_list(rt, prog->a, s);
    if (rt->has_exc) report_exc(rt, "inline handler");
}

void js_run_handlers(wpage *pg, wnode *target, int ev_, int key) {
    jsrt *rt = RT(pg);
    if (!rt || !rt->global) return;
    rt->steps = 0; rt->depth = 0; rt->has_exc = 0; rt->prevented = 0; rt->stopped = 0;
    jsval evo = make_event(rt, target, ev_, key);
    for (wnode *n = target; n && !rt->stopped; n = n->parent) {
        if (n->kind != 0) continue;
        run_attr_handler(rt, n, ev_, evo);
        for (wlistener *l = n->listeners; l && !rt->stopped; l = l->next)
            if (l->type == ev_) run_one(rt, mk_obj(l->fn), wrap_node(rt, n), evo);
    }
    if (!rt->stopped && (ev_ == WEV_CLICK || ev_ == WEV_KEYDOWN || ev_ == WEV_INPUT || ev_ == WEV_CHANGE || ev_ == WEV_SUBMIT))
        for (wlistener *l = rt->doc_listeners; l && !rt->stopped; l = l->next)
            if (l->type == ev_) run_one(rt, mk_obj(l->fn), mk_obj(rt->document), evo);
    for(wlistener *l=rt->win_listeners;l && !rt->stopped;l=l->next)
        if(l->type==ev_) run_one(rt,mk_obj(l->fn),mk_obj(rt->window),evo);
    drain_micro(rt);
    dirty(rt);
}

int js_event_prevented(wpage *pg) { jsrt *rt = RT(pg); return rt ? rt->prevented : 0; }

void js_fire_load(wpage *pg) {
    jsrt *rt = RT(pg);
    if (!rt || !rt->global) return;
    rt->steps = 0; rt->depth = 0; rt->has_exc = 0;
    rt->ready=1;
    jsval evo=make_event(rt,0,WEV_DOMREADY,0);
    if(evo.t==JT_OBJ) put_prop(rt,evo.u.o,"target",mk_obj(rt->document));
    for(wlistener *l=rt->doc_listeners;l;l=l->next) if(l->type==WEV_DOMREADY) run_one(rt,mk_obj(l->fn),mk_obj(rt->document),evo);
    for(wlistener *l=rt->win_listeners;l;l=l->next) if(l->type==WEV_DOMREADY) run_one(rt,mk_obj(l->fn),mk_obj(rt->window),evo);
    drain_micro(rt);
    rt->ready=2;
    evo=make_event(rt,0,WEV_LOAD,0);
    if(evo.t==JT_OBJ) put_prop(rt,evo.u.o,"target",mk_obj(rt->document));
    for(wlistener *l=rt->win_listeners;l;l=l->next) if(l->type==WEV_LOAD) run_one(rt,mk_obj(l->fn),mk_obj(rt->window),evo);
    if(pg->body && dom_attr(pg->body,"onload")) run_attr_handler(rt,pg->body,WEV_LOAD,evo);
    drain_micro(rt);
    dirty(rt);
}

void js_tick_timers(wpage *pg) {
    jsrt *rt = RT(pg);
    if (!rt || !rt->global || !pg->host || !pg->host->now_ms) return;
    drain_micro(rt);
    uint32_t now = pg->host->now_ms(pg->host->user);
    for (int i = 0; i < WEB_TIMERS; i++) {
        wtimer *t = &pg->timers[i];
        if (!t->used || (int32_t)(now - t->due) < 0) continue;
        jsobj *fn = t->fn;
        if (t->every) t->due = now + t->every; else t->used = 0;
        rt->steps = 0; rt->depth = 0; rt->has_exc = 0;
        call_val(rt, mk_obj(fn), UNDEF, 0, 0);
        if (rt->has_exc) { report_exc(rt, "timer"); t->used = 0; }
        drain_micro(rt);
        dirty(rt);
        if (pg->nav_pending) return;
    }
}
