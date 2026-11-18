#include <stdint.h>
#include <stddef.h>
#include "mpy.h"

extern void  shell_print(char *text);
extern int   merden_read_line(char *buf, int max);
extern void *kmalloc(size_t n);
extern void  kfree(void *p);
extern void  *memset(void *d, int c, size_t n);
extern void  *memcpy(void *d, const void *s, size_t n);
extern void  *memmove(void *d, const void *s, size_t n);
extern int    memcmp(const void *a, const void *b, size_t n);

extern volatile int mpy_break_flag __attribute__((weak));          /* Ctrl+C pressed */
extern void     mpy_refresh(void)            __attribute__((weak)); /* redraw the terminal window */
extern uint32_t klog_uptime_ms(void)         __attribute__((weak));
extern void     task_sleep_ms(uint32_t ms)   __attribute__((weak));

#define ID_EXC_INIT 0x3fff            /* BaseException.__init__ (builtin id outside the table) */
typedef int64_t  i64;
typedef uint64_t u64;
typedef uint8_t  u8;
typedef uint32_t u32;

static u8    *ar;
static size_t ar_n, ar_cap;
static void  *g_jb[5];            /* __builtin_setjmp buffer: fatal errors (out of memory) */
static int    g_fatal;            /* 1 = out of memory */
static char  *g_stack_lim;        /* lowest allowed stack address */

#define STACK_BUDGET (52 * 1024)

static void fatal(int code) { g_fatal = code; __builtin_longjmp(g_jb, 1); }

typedef struct chunk { struct chunk *next; size_t cap; } chunk;
static chunk *ar_chunks;
static size_t ar_total;
static void *g_bins[40];
#define AR_CHUNK (2u << 20)
#define AR_MAX   (40u << 20)
#define AR_HDR   16u

/* new arena chunk (the arena is a chain of chunks so small scripts stay small and big ones can grow) */
static int chunk_new(size_t need, int fatal_on_fail) {
    size_t size = AR_CHUNK;
    if (need + AR_HDR > size) size = need + AR_HDR;
    if (ar_total + size > AR_MAX) { if (fatal_on_fail) fatal(1); return 0; }
    chunk *c = (chunk *)kmalloc(size);
    if (!c) { if (fatal_on_fail) fatal(1); return 0; }
    c->next = ar_chunks; c->cap = size; ar_chunks = c; ar_total += size;
    ar = (u8 *)c + AR_HDR; ar_n = 0; ar_cap = size - AR_HDR;
    return 1;
}
static void arena_free(void) {
    while (ar_chunks) { chunk *n = ar_chunks->next; kfree(ar_chunks); ar_chunks = n; }
    ar = 0; ar_n = ar_cap = 0; ar_total = 0;
    for (int i = 0; i < 40; i++) g_bins[i] = 0;
}

static void *amalloc(size_t n) {
    n = (n + 7u) & ~(size_t)7u;
    if (ar_n + n > ar_cap && n >= (AR_CHUNK >> 3)) {
        /* big block: its own chunk, the current chunk keeps its free tail */
        size_t size = n + AR_HDR;
        if (ar_total + size > AR_MAX) fatal(1);
        chunk *c = (chunk *)kmalloc(size);
        if (!c) fatal(1);
        c->next = ar_chunks; c->cap = size; ar_chunks = c; ar_total += size;
        void *bp = (u8 *)c + AR_HDR;
        memset(bp, 0, n);
        return bp;
    }
    if (ar_n + n > ar_cap) chunk_new(n, 1);
    void *p = ar + ar_n;
    ar_n += n;
    memset(p, 0, n);
    return p;
}

/* grow the most recently allocated block in place (no copy, no garbage): returns 1 on success */
static int ar_extend(void *p, size_t oldn, size_t newn) {
    oldn = (oldn + 7u) & ~(size_t)7u; newn = (newn + 7u) & ~(size_t)7u;
    if ((u8 *)p + oldn != ar + ar_n || ar_n + (newn - oldn) > ar_cap) return 0;
    memset(ar + ar_n, 0, newn - oldn);
    ar_n += newn - oldn;
    return 1;
}

/* size-class free lists: buffers released when a list/dict grows are reused instead of becoming garbage */
static void *g_bins[40];
static int ceil_log2(size_t n) { int b = 5; while (((size_t)1 << b) < n) b++; return b; }
static void *abuf(size_t n) {
    int b = ceil_log2(n); size_t sz = (size_t)1 << b;
    void *p = g_bins[b];
    if (p) { g_bins[b] = *(void **)p; memset(p, 0, sz); return p; }
    return amalloc(sz);
}
static void abuf_free(void *p, size_t n) {
    if (!p) return;
    int b = ceil_log2(n); *(void **)p = g_bins[b]; g_bins[b] = p;
}

static int stack_low(void) { char c; return &c < g_stack_lim; }

/* ---------------------------------------------------------------- small helpers */
static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static int seq(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }

/* ---------------------------------------------------------------- values */
enum { T_NONE = 0, T_BOOL, T_INT, T_FLOAT, T_STR, T_LIST, T_TUPLE, T_DICT, T_SET, T_FUNC, T_BUILTIN,
       T_BMETH, T_UMETH, T_CLASS, T_INST, T_RANGE, T_MODULE, T_SUPER, T_ERR };

typedef struct { u8 t; union { i64 i; double d; void *p; }; } val;

typedef struct sbuf { int used, cap; char d[1]; } sbuf;
typedef struct { int len; u32 h; sbuf *buf; char *s; } str;
typedef struct { int n, cap; val *a; } list;                       /* list and tuple */
typedef struct { int used, live, cap, icap; val *k, *v; u32 *hs; int *idx; } dict;   /* dict and set */
typedef struct { i64 a, b, c; } range_t;
typedef struct { val self; int id; } bmeth;
typedef struct { val self; val fn; } umeth;

static val V(u8 t) { val v; v.t = t; v.i = 0; return v; }
static val vint(i64 i) { val v; v.t = T_INT; v.i = i; return v; }
static val vflt(double d) { val v; v.t = T_FLOAT; v.i = 0; v.d = d; return v; }
static val vbool(int b) { val v; v.t = T_BOOL; v.i = b ? 1 : 0; return v; }
static val vp(u8 t, void *p) { val v; v.t = t; v.i = 0; v.p = p; return v; }
#define NONE_V V(T_NONE)
#define ERRV   V(T_ERR)

static u32 hash_bytes(const char *s, int n) {
    u32 h = 2166136261u;
    for (int i = 0; i < n; i++) { h ^= (u8)s[i]; h *= 16777619u; }
    return h;
}
static str *snew(const char *s, int n) {
    str *r = (str *)amalloc(sizeof(str) + (size_t)n + 1);
    r->s = (char *)(r + 1);
    r->len = n;
    if (n) memcpy(r->s, s, (size_t)n);
    r->s[n] = 0;
    r->h = hash_bytes(r->s, n) | 1u;
    return r;
}
static u32 str_hash(str *s) { if (!s->h) s->h = hash_bytes(s->s, s->len) | 1u; return s->h; }
static val vstr(const char *s, int n) { return vp(T_STR, snew(s, n)); }
static val vcs(const char *s) { return vstr(s, slen(s)); }
#define STR(v) ((str *)(v).p)
#define LST(v) ((list *)(v).p)
#define DCT(v) ((dict *)(v).p)

static int is_int(val v) { return v.t == T_INT || v.t == T_BOOL; }
static int is_num(val v) { return v.t == T_INT || v.t == T_BOOL || v.t == T_FLOAT; }
static double to_d(val v) { return v.t == T_FLOAT ? v.d : (double)v.i; }

static list *lnew(int cap) {
    list *l = (list *)amalloc(sizeof(list));
    if (cap < 4) cap = 4;
    l->a = (val *)abuf(sizeof(val) * (size_t)cap);
    l->cap = cap;
    return l;
}
static void lpush(list *l, val v) {
    if (l->n == l->cap) {
        int nc = l->cap < 1024 ? l->cap * 2 : l->cap + l->cap / 2;
        val *na = (val *)abuf(sizeof(val) * (size_t)nc);
        memcpy(na, l->a, sizeof(val) * (size_t)l->n);
        abuf_free(l->a, sizeof(val) * (size_t)l->cap);
        l->a = na; l->cap = nc;
    }
    l->a[l->n++] = v;
}
static val vlist(list *l) { return vp(T_LIST, l); }
static val vtuple(list *l) { return vp(T_TUPLE, l); }

/* ---------------------------------------------------------------- output */
typedef struct { char *p; int n, cap; } sb_t;
static sb_t *g_cap;               /* capture buffer (str(), format ...) or NULL = console */
static char  ob[256];
static int   on;
static u32   last_refresh;

static void sb_add(sb_t *b, const char *s, int n) {
    if (b->n + n + 1 > b->cap) {
        int nc = b->cap ? b->cap * 2 : 32;
        while (nc < b->n + n + 1) nc *= 2;
        if (b->p && ar_extend(b->p, (size_t)b->cap, (size_t)nc)) { b->cap = nc; goto have_room; }
        char *np = (char *)abuf((size_t)nc);
        if (b->n) memcpy(np, b->p, (size_t)b->n);
        if (b->p) abuf_free(b->p, (size_t)b->cap);
        b->p = np; b->cap = nc;
    }
have_room:
    memcpy(b->p + b->n, s, (size_t)n);
    b->n += n;
    b->p[b->n] = 0;
}
static val vstr_sb(sb_t *b) { val r = vstr(b->p ? b->p : "", b->n); if (b->p && b->cap) { abuf_free(b->p, (size_t)b->cap); } b->p = 0; b->n = 0; b->cap = 0; return r; }
#define sb_lit(b, s) sb_add((b), s, (int)sizeof(s) - 1)
#define sb_cs(b, s) do { const char *_s = (s); sb_add((b), _s, slen(_s)); } while (0)
static void out_flush(void) {
    if (on) { ob[on] = 0; shell_print(ob); on = 0; }
}
static u32 now_ms(void) { return klog_uptime_ms ? klog_uptime_ms() : 0; }
static void maybe_refresh(void) {
    if (!mpy_refresh) return;
    u32 t = now_ms();
    if (t - last_refresh > 40) { last_refresh = t; mpy_refresh(); }
}
static void emit(const char *s, int n) {
    if (g_cap) { sb_add(g_cap, s, n); return; }
    for (int i = 0; i < n; i++) {
        if (s[i] == 0) continue;
        ob[on++] = s[i];
        if (on >= 250 || s[i] == '\n') { out_flush(); if (s[i] == '\n') maybe_refresh(); }
    }
}
static void emits(const char *s) { emit(s, slen(s)); }

/* ---------------------------------------------------------------- 64-bit integer helpers (no libgcc) */
static u64 udivmod64(u64 a, u64 b, u64 *rem) {
    if ((a >> 32) == 0 && (b >> 32) == 0) {
        u32 x = (u32)a, y = (u32)b;
        if (rem) *rem = x % y;
        return x / y;
    }
    u64 q = 0, r = 0;
    for (int i = 63; i >= 0; i--) {
        r = (r << 1) | ((a >> i) & 1);
        if (r >= b) { r -= b; q |= (u64)1 << i; }
    }
    if (rem) *rem = r;
    return q;
}
/* floor division / modulo with Python semantics; b != 0 */
static void idivmod(i64 a, i64 b, i64 *q, i64 *m) {
    int na = a < 0, nb = b < 0;
    u64 ua = na ? (u64)0 - (u64)a : (u64)a, ub = nb ? (u64)0 - (u64)b : (u64)b, r;
    u64 uq = udivmod64(ua, ub, &r);
    i64 qq = (na != nb) ? -(i64)uq : (i64)uq;
    i64 rr = na ? -(i64)r : (i64)r;
    if (rr != 0 && ((rr < 0) != (b < 0))) { qq -= 1; rr += b; }
    if (q) *q = qq;
    if (m) *m = rr;
}
static int mul_ovf(i64 a, i64 b, i64 *r) {
    if (a == 0 || b == 0) { *r = 0; return 0; }
    i64 lim = 3037000499LL;   /* sqrt(2^63) */
    if (a > -lim && a < lim && b > -lim && b < lim) { *r = a * b; return 0; }
    double d = (double)a * (double)b;
    if (d > 9.2e18 || d < -9.2e18) return 1;
    u64 ua = a < 0 ? (u64)0 - (u64)a : (u64)a, ub = b < 0 ? (u64)0 - (u64)b : (u64)b;
    u64 p = ua * ub;
    if (ub && udivmod64(p, ub, 0) != ua) return 1;
    if ((a < 0) != (b < 0)) { if (p > ((u64)1 << 63)) return 1; *r = (i64)((u64)0 - p); }
    else { if (p >= ((u64)1 << 63)) return 1; *r = (i64)p; }
    return 0;
}
static int add_ovf(i64 a, i64 b, i64 *r) {
    i64 s = (i64)((u64)a + (u64)b);
    if (((a ^ s) & (b ^ s)) < 0) return 1;
    *r = s; return 0;
}
static int sub_ovf(i64 a, i64 b, i64 *r) {
    i64 s = (i64)((u64)a - (u64)b);
    if (((a ^ b) & (a ^ s)) < 0) return 1;
    *r = s; return 0;
}

static int fmt_i64(i64 v, char *out) {      /* returns length, NUL-terminated */
    char t[24]; int n = 0, neg = v < 0, k = 0;
    u64 u = neg ? (u64)0 - (u64)v : (u64)v;
    if (u == 0) t[n++] = '0';
    while (u) { u64 r; u = udivmod64(u, 10, &r); t[n++] = (char)('0' + (int)r); }
    if (neg) out[k++] = '-';
    while (n) out[k++] = t[--n];
    out[k] = 0;
    return k;
}

/* ---------------------------------------------------------------- floats (x87, long double for digit generation) */
static long double ld_pow10(int n) {
    long double r = 1.0L, b = 10.0L;
    unsigned e = n < 0 ? (unsigned)(-n) : (unsigned)n;
    while (e) { if (e & 1) r *= b; b *= b; e >>= 1; }
    return n < 0 ? 1.0L / r : r;
}
static int d_isnan(double x) { return x != x; }
static int d_isinf(double x) { return !d_isnan(x) && d_isnan(x - x); }
static double d_floor(double x) {
    if (d_isnan(x) || d_isinf(x) || x > 4.5e15 || x < -4.5e15) return x;
    i64 i = (i64)x;
    double f = (double)i;
    return f > x ? f - 1.0 : f;
}
static double d_ceil(double x) { return -d_floor(-x); }

/* shortest digits that round-trip: x > 0 finite; writes up to 17 digits, returns count; *e10 = exponent of first digit */
static int float_digits(double x, char *dig, int *e10out) {
    union { double d; u32 w[2]; } u; u.d = x;
    int be = (int)((u.w[1] >> 20) & 0x7ff) - 1023;
    int e10 = (int)(be * 0.30103);
    long double y = (long double)x / ld_pow10(e10);
    while (y >= 10.0L) { y /= 10.0L; e10++; }
    while (y < 1.0L) { y *= 10.0L; e10--; }
    for (int p = 1; p <= 17; p++) {
        long double m = y * ld_pow10(p - 1) + 0.5L;
        u64 mant = (u64)m;
        int e = e10;
        u64 lim = 1; for (int i = 0; i < p; i++) lim *= 10;
        if (mant >= lim) { mant = lim / 10; e++; }
        long double r = (long double)mant * ld_pow10(e - (p - 1));
        if ((double)r == x || p == 17) {
            for (int i = p - 1; i >= 0; i--) { u64 rr; mant = udivmod64(mant, 10, &rr); dig[i] = (char)('0' + (int)rr); }
            int n = p;
            while (n > 1 && dig[n - 1] == '0') n--;
            *e10out = e;
            return n;
        }
    }
    return 0;
}

static int fmt_double(double x, char *out) {       /* Python repr() of a float */
    int k = 0;
    if (d_isnan(x)) { out[0]='n'; out[1]='a'; out[2]='n'; out[3]=0; return 3; }
    if (d_isinf(x)) { const char *s = x < 0 ? "-inf" : "inf"; int n = slen(s); memcpy(out, s, (size_t)n + 1); return n; }
    union { double d; u32 w[2]; } u; u.d = x;
    if (x < 0 || (x == 0 && (u.w[1] >> 31))) { out[k++] = '-'; x = -x; }
    if (x == 0) { out[k++]='0'; out[k++]='.'; out[k++]='0'; out[k] = 0; return k; }
    char dig[20]; int e10;
    int n = float_digits(x, dig, &e10);
    if (e10 >= -4 && e10 < 16) {
        if (e10 >= 0) {
            for (int i = 0; i <= e10; i++) out[k++] = i < n ? dig[i] : '0';
            out[k++] = '.';
            if (n > e10 + 1) for (int i = e10 + 1; i < n; i++) out[k++] = dig[i];
            else out[k++] = '0';
        } else {
            out[k++] = '0'; out[k++] = '.';
            for (int i = 0; i < -e10 - 1; i++) out[k++] = '0';
            for (int i = 0; i < n; i++) out[k++] = dig[i];
        }
    } else {
        out[k++] = dig[0];
        if (n > 1) { out[k++] = '.'; for (int i = 1; i < n; i++) out[k++] = dig[i]; }
        out[k++] = 'e';
        int ee = e10;
        if (ee < 0) { out[k++] = '-'; ee = -ee; } else out[k++] = '+';
        if (ee < 10) out[k++] = '0';
        k += fmt_i64(ee, out + k);
    }
    out[k] = 0;
    return k;
}

/* fixed notation with `prec` decimals (like '%.Nf'), x finite */
static int fmt_fixed(double x, int prec, char *out) {
    int k = 0;
    union { double d; u32 w[2]; } u; u.d = x;
    int neg = (u.w[1] >> 31) != 0;
    if (neg) x = -x;
    if (prec > 17) prec = 17;
    long double sc = (long double)x * ld_pow10(prec) + 0.5L;
    char t[48]; int tn = 0;
    if (sc >= 9.0e18L) {         /* huge value: integer digits from the shortest repr, padded with zeros */
        char dig[20]; int e10, n = float_digits(x, dig, &e10);
        if (neg) out[k++] = '-';
        for (int i = 0; i <= e10; i++) out[k++] = i < n ? dig[i] : '0';
        if (prec) { out[k++] = '.'; for (int i = 0; i < prec; i++) out[k++] = '0'; }
        out[k] = 0; return k;
    }
    u64 m = (u64)sc, r;
    for (;;) { m = udivmod64(m, 10, &r); t[tn++] = (char)('0' + (int)r); if (!m) break; }
    while (tn <= prec) t[tn++] = '0';
    if (neg) {   /* '-0.00' -> keep sign only if some digit is non-zero */
        int nz = 0; for (int i = 0; i < tn; i++) if (t[i] != '0') nz = 1;
        if (nz) out[k++] = '-';
    }
    for (int i = tn - 1; i >= prec; i--) out[k++] = t[i];
    if (prec) { out[k++] = '.'; for (int i = prec - 1; i >= 0; i--) out[k++] = t[i]; }
    out[k] = 0;
    return k;
}

/* parse a decimal float literal: [digits][.digits][e[+-]digits] */
static double parse_float(const char *s, int n) {
    long double v = 0; int i = 0, dec = 0, seen = 0, ex = 0;
    for (; i < n && s[i] >= '0' && s[i] <= '9'; i++) v = v * 10 + (s[i] - '0');
    if (i < n && s[i] == '.') { i++; for (; i < n && s[i] >= '0' && s[i] <= '9'; i++) { v = v * 10 + (s[i] - '0'); dec++; } }
    if (i < n && (s[i] == 'e' || s[i] == 'E')) {
        i++; int en = 0;
        if (i < n && (s[i] == '+' || s[i] == '-')) { en = s[i] == '-'; i++; }
        for (; i < n && s[i] >= '0' && s[i] <= '9'; i++) { ex = ex * 10 + (s[i] - '0'); seen = 1; if (ex > 5000) ex = 5000; }
        if (en) ex = -ex;
    }
    (void)seen;
    ex -= dec;
    if (ex) v = ex < 0 ? v / ld_pow10(-ex) : v * ld_pow10(ex);
    return (double)v;
}

/* x87 math */
static double x_sqrt(double x) { double r; __asm__("fsqrt" : "=t"(r) : "0"(x)); return r; }
static double x_sin(double x) { double r; __asm__("fsin" : "=t"(r) : "0"(x)); return r; }
static double x_cos(double x) { double r; __asm__("fcos" : "=t"(r) : "0"(x)); return r; }
static double x_atan2(double y, double x) { double r; __asm__("fpatan" : "=t"(r) : "0"(x), "u"(y) : "st(1)"); return r; }
static long double xl_log2(long double x) { long double r, one = 1.0L; __asm__("fyl2x" : "=t"(r) : "0"(x), "u"(one) : "st(1)"); return r; }
static long double xl_pow2(long double x) {          /* 2^x */
    long double ip, fr, r, dummy;
    { long double t; __asm__("frndint" : "=t"(t) : "0"(x)); ip = t; if (ip > x) ip -= 1.0L; }
    fr = x - ip;
    __asm__("f2xm1" : "=t"(r) : "0"(fr));
    r += 1.0L;
    long double r0 = r;
    __asm__("fscale" : "=t"(r), "=u"(dummy) : "0"(r0), "1"(ip));
    return r;
}
static double x_log2(double x) { return (double)xl_log2((long double)x); }
static double x_pow2(double x) { return (double)xl_pow2((long double)x); }
static double x_fmod(double a, double b) { double r, d2; __asm__("1: fprem; fnstsw %%ax; sahf; jp 1b" : "=t"(r), "=u"(d2) : "0"(a), "1"(b) : "ax", "cc"); return r; }
static double x_tan(double x) { return x_sin(x) / x_cos(x); }
static double x_atan(double x) { return x_atan2(x, 1.0); }
#define LN2 0.6931471805599453
#define LOG10_2 0.30102999566398120
static double x_exp(double x) { return (double)xl_pow2((long double)x * 1.4426950408889634074L); }
static double x_log(double x) { return (double)(xl_log2((long double)x) * 0.69314718055994530942L); }
static double x_pow(double a, double b) {
    if (b == 0) return 1.0;
    if (a == 0) return 0.0;
    if (a < 0) {
        double ib = d_floor(b);
        if (ib != b) return 0.0 / 0.0;
        double r = (double)xl_pow2((long double)b * xl_log2((long double)-a));
        return x_fmod(ib, 2.0) != 0 ? -r : r;
    }
    return (double)xl_pow2((long double)b * xl_log2((long double)a));
}

/* ---------------------------------------------------------------- classes / instances */
typedef struct cls { str *name; struct cls *base; dict *attrs; } cls;
typedef struct { cls *c; dict *attrs; } inst;

static int cur_line;
static int g_unw_line, g_ntb;
static val g_exc;                 /* the exception in flight (T_INST) */
static int g_err_line;

static val  call_val(val f, val *args, int n, str **kn, val *kv, int nk);
static int write_val(val v, int repr);
static val  to_str_val(val v, int repr);

static val *dget(dict *d, val key);

/* ---------------------------------------------------------------- equality / hashing */
static int veq(val a, val b) {
    if (is_num(a) && is_num(b)) {
        if (a.t != T_FLOAT && b.t != T_FLOAT) return a.i == b.i;
        return to_d(a) == to_d(b);
    }
    if (a.t != b.t) return 0;
    switch (a.t) {
    case T_NONE: return 1;
    case T_STR: { str *x = STR(a), *y = STR(b); return x == y || (x->len == y->len && !(x->h && y->h && x->h != y->h) && memcmp(x->s, y->s, (size_t)x->len) == 0); }
    case T_LIST: case T_TUPLE: {
        list *x = LST(a), *y = LST(b);
        if (x == y) return 1;
        if (x->n != y->n) return 0;
        for (int i = 0; i < x->n; i++) if (!veq(x->a[i], y->a[i])) return 0;
        return 1;
    }
    case T_RANGE: { range_t *x = (range_t *)a.p, *y = (range_t *)b.p; return x->a == y->a && x->b == y->b && x->c == y->c; }
    case T_DICT: case T_SET: {
        dict *x = DCT(a), *y = DCT(b);
        if (x == y) return 1;
        if (x->live != y->live) return 0;
        for (int i = 0; i < x->used; i++) {
            if (x->k[i].t == T_ERR) continue;
            val *o = dget(y, x->k[i]);
            if (!o) return 0;
            if (a.t == T_DICT && !veq(x->v[i], *o)) return 0;
        }
        return 1;
    }
    default: return a.p == b.p;
    }
}

static int vhash(val k, u32 *h) {
    switch (k.t) {
    case T_NONE: *h = 0x9e3779b1u; return 1;
    case T_BOOL: case T_INT: { u32 x = (u32)k.i ^ ((u32)(k.i >> 32) * 0x9e3779b1u); x ^= x >> 15; x *= 0x85ebca6bu; x ^= x >> 13; *h = x; return 1; }
    case T_FLOAT: {
        double d = k.d;
        if (d == d_floor(d) && d > -9e18 && d < 9e18) return vhash(vint((i64)d), h);
        union { double d; u32 w[2]; } u; u.d = d; *h = u.w[0] * 31u + u.w[1]; return 1;
    }
    case T_STR: *h = str_hash(STR(k)); return 1;
    case T_TUPLE: {
        list *l = LST(k); u32 acc = 0x345678u;
        for (int i = 0; i < l->n; i++) { u32 e; if (!vhash(l->a[i], &e)) return 0; acc = (acc ^ e) * 1000003u; }
        *h = acc; return 1;
    }
    case T_LIST: case T_DICT: case T_SET: return 0;
    default: *h = (u32)(uintptr_t)k.p * 2654435761u; return 1;
    }
}

/* ---------------------------------------------------------------- dict / set */
static dict *dnew(void) { return (dict *)amalloc(sizeof(dict)); }

static void dgrow(dict *d) {
    int nc = d->cap ? d->cap * 2 : 8;
    if (d->live < d->cap / 2 && d->cap) nc = d->cap;          /* mostly tombstones: just compact */
    val *nk = (val *)abuf(sizeof(val) * (size_t)nc), *nv = (val *)abuf(sizeof(val) * (size_t)nc);
    u32 *nh = (u32 *)abuf(4u * (size_t)nc);
    int ic = 16; while (ic < nc * 2) ic *= 2;
    int *ni = (int *)abuf(4u * (size_t)ic);
    int j = 0;
    for (int i = 0; i < d->used; i++) {
        if (d->k[i].t == T_ERR) continue;
        nk[j] = d->k[i]; nv[j] = d->v[i]; nh[j] = d->hs[i];
        u32 s = nh[j] & (u32)(ic - 1);
        while (ni[s]) s = (s + 1) & (u32)(ic - 1);
        ni[s] = j + 1;
        j++;
    }
    if (d->k) { abuf_free(d->k, sizeof(val) * (size_t)d->cap); abuf_free(d->v, sizeof(val) * (size_t)d->cap); abuf_free(d->hs, 4u * (size_t)d->cap); abuf_free(d->idx, 4u * (size_t)d->icap); }
    d->k = nk; d->v = nv; d->hs = nh; d->idx = ni; d->cap = nc; d->icap = ic; d->used = j; d->live = j;
}
static int dfind(dict *d, val key, u32 h) {
    if (!d->icap) return -1;
    u32 m = (u32)d->icap - 1, i = h & m;
    for (;;) {
        int e = d->idx[i];
        if (!e) return -1;
        e--;
        if (d->k[e].t != T_ERR && d->hs[e] == h && veq(d->k[e], key)) return e;
        i = (i + 1) & m;
    }
}
static val *dget(dict *d, val key) {
    u32 h; if (!vhash(key, &h)) return 0;
    int e = dfind(d, key, h);
    return e < 0 ? 0 : &d->v[e];
}
static val *dgets(dict *d, str *name) { return dget(d, vp(T_STR, name)); }
/* returns 0 if the key is unhashable */
static int dset(dict *d, val key, val v) {
    u32 h; if (!vhash(key, &h)) return 0;
    int e = dfind(d, key, h);
    if (e >= 0) { d->v[e] = v; return 1; }
    if (d->used == d->cap) dgrow(d);
    e = d->used++;
    d->k[e] = key; d->v[e] = v; d->hs[e] = h; d->live++;
    u32 m = (u32)d->icap - 1, i = h & m;
    while (d->idx[i]) i = (i + 1) & m;
    d->idx[i] = e + 1;
    return 1;
}
static int ddel(dict *d, val key) {
    u32 h; if (!vhash(key, &h)) return 0;
    int e = dfind(d, key, h);
    if (e < 0) return 0;
    d->k[e] = V(T_ERR); d->v[e] = NONE_V; d->live--;
    return 1;
}
static void dset_s(dict *d, str *k, val v) { dset(d, vp(T_STR, k), v); }

/* ---------------------------------------------------------------- interned names used by the runtime */
static str *S_init, *S_str, *S_repr, *S_args, *S_eq, *S_len, *S_getitem, *S_setitem, *S_iter, *S_next,
           *S_contains, *S_name, *S_lt, *S_add, *S_call, *S_bool, *S_class, *S_dict, *S_sub, *S_mul, *S_hash;

/* ---------------------------------------------------------------- exception classes */
static cls *C_BaseException, *C_Exception, *C_ArithmeticError, *C_ZeroDivisionError, *C_OverflowError,
           *C_LookupError, *C_IndexError, *C_KeyError, *C_ValueError, *C_TypeError, *C_NameError,
           *C_AttributeError, *C_RuntimeError, *C_RecursionError, *C_NotImplementedError, *C_StopIteration,
           *C_AssertionError, *C_ImportError, *C_OSError, *C_KeyboardInterrupt, *C_MemoryError, *C_SystemExit,
           *C_EOFError, *C_SyntaxError, *C_UnboundLocalError;
static cls *C_object, *C_ModuleNotFoundError;
static dict *g_builtins;

static cls *cls_new(const char *name, cls *base) {
    cls *c = (cls *)amalloc(sizeof(cls));
    c->name = snew(name, slen(name)); c->base = base; c->attrs = dnew();
    return c;
}
static cls *mkexc(const char *name, cls *base) {
    cls *c = cls_new(name, base);
    dset_s(g_builtins, c->name, vp(T_CLASS, c));
    return c;
}
static int cls_sub(cls *c, cls *base) { for (; c; c = c->base) if (c == base) return 1; return 0; }

static val make_inst(cls *c) {
    inst *o = (inst *)amalloc(sizeof(inst));
    o->c = c; o->attrs = dnew();
    return vp(T_INST, o);
}
static val make_exc(cls *c, const char *msg) {
    val e = make_inst(c);
    list *t = lnew(1);
    if (msg) lpush(t, vcs(msg));
    dset_s(((inst *)e.p)->attrs, S_args, vtuple(t));
    return e;
}
static val raise_(cls *c, const char *msg) { g_exc = make_exc(c, msg); g_err_line = cur_line; g_unw_line = cur_line; g_ntb = 0; return ERRV; }
static val raise2(cls *c, const char *a, const char *b) {
    sb_t sb = {0, 0, 0}; sb_add(&sb, a, slen(a)); sb_add(&sb, b, slen(b));
    return raise_(c, sb.p);
}
static val raise3(cls *c, const char *a, const char *b, const char *d) {
    sb_t sb = {0, 0, 0}; sb_add(&sb, a, slen(a)); sb_add(&sb, b, slen(b)); sb_add(&sb, d, slen(d));
    return raise_(c, sb.p);
}
#define IS_ERR(v) ((v).t == T_ERR)
#define TRY(x) ({ val _t = (x); if (IS_ERR(_t)) return _t; _t; })

static cls *cls_of(val v) { return v.t == T_INST ? ((inst *)v.p)->c : 0; }
static int is_exc_inst(val v) { return v.t == T_INST && cls_sub(((inst *)v.p)->c, C_BaseException); }

static val *cls_lookup(cls *c, str *name) {
    for (; c; c = c->base) { val *r = dgets(c->attrs, name); if (r) return r; }
    return 0;
}

/* ---------------------------------------------------------------- type names, truthiness, comparison */
static const char *type_name(val v) {
    switch (v.t) {
    case T_NONE: return "NoneType"; case T_BOOL: return "bool"; case T_INT: return "int"; case T_FLOAT: return "float";
    case T_STR: return "str"; case T_LIST: return "list"; case T_TUPLE: return "tuple"; case T_DICT: return "dict";
    case T_SET: return "set"; case T_FUNC: return "function"; case T_BUILTIN: return "builtin_function_or_method";
    case T_BMETH: case T_UMETH: return "method"; case T_CLASS: return "type"; case T_RANGE: return "range";
    case T_MODULE: return "module"; case T_SUPER: return "super"; case T_INST: return ((inst *)v.p)->c->name->s;
    }
    return "object";
}

static val   call_method_named(val self, str *name, val *args, int n, int *found);
static int   truthy_inst(val v);

static int truthy(val v) {
    switch (v.t) {
    case T_NONE: return 0;
    case T_BOOL: case T_INT: return v.i != 0;
    case T_FLOAT: return v.d != 0.0;
    case T_STR: return STR(v)->len != 0;
    case T_LIST: case T_TUPLE: return LST(v)->n != 0;
    case T_DICT: case T_SET: return DCT(v)->live != 0;
    case T_RANGE: { range_t *r = (range_t *)v.p; return r->c > 0 ? r->a < r->b : r->a > r->b; }
    case T_INST: return truthy_inst(v);
    default: return 1;
    }
}

/* ordering: returns 1 and sets *r to -1/0/1 when comparable */
static int vcmp(val a, val b, int *r) {
    if (is_num(a) && is_num(b)) {
        if (a.t != T_FLOAT && b.t != T_FLOAT) { *r = a.i < b.i ? -1 : a.i > b.i ? 1 : 0; return 1; }
        double x = to_d(a), y = to_d(b);
        if (d_isnan(x) || d_isnan(y)) { *r = 2; return 1; }
        *r = x < y ? -1 : x > y ? 1 : 0; return 1;
    }
    if (a.t == T_STR && b.t == T_STR) {
        str *x = STR(a), *y = STR(b);
        int n = x->len < y->len ? x->len : y->len;
        for (int i = 0; i < n; i++) { u8 p = (u8)x->s[i], q = (u8)y->s[i]; if (p != q) { *r = p < q ? -1 : 1; return 1; } }
        *r = x->len < y->len ? -1 : x->len > y->len ? 1 : 0; return 1;
    }
    if ((a.t == T_LIST && b.t == T_LIST) || (a.t == T_TUPLE && b.t == T_TUPLE)) {
        list *x = LST(a), *y = LST(b);
        int n = x->n < y->n ? x->n : y->n;
        for (int i = 0; i < n; i++) {
            if (veq(x->a[i], y->a[i])) continue;
            return vcmp(x->a[i], y->a[i], r);
        }
        *r = x->n < y->n ? -1 : x->n > y->n ? 1 : 0; return 1;
    }
    return 0;
}

/* ================================================================ source preparation (UTF-8 -> cp1251) */
static int uni_to_1251(u32 c) {
    if (c < 0x80) return (int)c;
    if (c >= 0x410 && c <= 0x44F) return (int)(0xC0 + (c - 0x410));
    switch (c) {
    case 0x401: return 0xA8; case 0x451: return 0xB8; case 0x404: return 0xAA; case 0x454: return 0xBA;
    case 0x406: return 0xB2; case 0x456: return 0xB3; case 0x407: return 0xAF; case 0x457: return 0xBF;
    case 0x490: return 0xA5; case 0x491: return 0xB4; case 0x40E: return 0xA1; case 0x45E: return 0xA2;
    case 0x2013: return 0x96; case 0x2014: return 0x97; case 0x2018: return 0x91; case 0x2019: return 0x92;
    case 0x201C: return 0x93; case 0x201D: return 0x94; case 0x2026: return 0x85; case 0x2116: return 0xB9;
    case 0x2022: return 0x95; case 0xAB: return 0xAB; case 0xBB: return 0xBB; case 0xB0: return 0xB0;
    case 0xA0: return 0xA0; case 0xA9: return 0xA9; case 0xAE: return 0xAE; case 0xB1: return 0xB1;
    case 0xB7: return 0xB7; case 0xA7: return 0xA7;
    }
    return '?';
}

static int c1251_to_uni(u8 c) {
    if (c < 0x80) return c;
    if (c >= 0xC0) return 0x410 + (c - 0xC0);
    switch (c) { case 0xA8: return 0x401; case 0xB8: return 0x451; case 0xAA: return 0x404; case 0xBA: return 0x454; case 0xB2: return 0x406; case 0xB3: return 0x456;
    case 0xAF: return 0x407; case 0xBF: return 0x457; case 0xA5: return 0x490; case 0xB4: return 0x491; case 0xA1: return 0x40E; case 0xA2: return 0x45E;
    case 0x96: return 0x2013; case 0x97: return 0x2014; case 0xB9: return 0x2116; }
    return c;
}

static int utf8_valid_multibyte(const u8 *s, int n) {      /* 1 = valid UTF-8 with at least one multibyte sequence */
    int multi = 0;
    for (int i = 0; i < n; ) {
        u8 c = s[i];
        if (c < 0x80) { i++; continue; }
        int len = (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
        if (!len || i + len > n) return 0;
        for (int k = 1; k < len; k++) if ((s[i + k] & 0xC0) != 0x80) return 0;
        multi = 1; i += len;
    }
    return multi;
}

/* returns a NUL-terminated cp1251 copy of the source with LF line endings and a trailing newline */
static char *prepare_source(const char *src, int *outlen) {
    int n = slen(src);
    const u8 *s = (const u8 *)src;
    if (n >= 3 && s[0] == 0xEF && s[1] == 0xBB && s[2] == 0xBF) { s += 3; n -= 3; }
    int utf = utf8_valid_multibyte(s, n);
    char *o = (char *)amalloc((size_t)n + 3);
    int k = 0;
    for (int i = 0; i < n; ) {
        u8 c = s[i];
        if (c == '\r') { i++; if (i < n && s[i] == '\n') i++; o[k++] = '\n'; continue; }
        if (utf && c >= 0x80) {
            int len = (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : 4;
            u32 cp = len == 2 ? (c & 0x1F) : len == 3 ? (c & 0x0F) : (c & 0x07);
            for (int j = 1; j < len; j++) cp = (cp << 6) | (s[i + j] & 0x3F);
            o[k++] = (char)uni_to_1251(cp);
            i += len;
            continue;
        }
        o[k++] = (char)c; i++;
    }
    if (k == 0 || o[k - 1] != '\n') o[k++] = '\n';
    o[k] = 0;
    *outlen = k;
    return o;
}

/* ================================================================ lexer */
enum { TK_EOF, TK_NL, TK_INDENT, TK_DEDENT, TK_NAME, TK_NUM, TK_STR, TK_FSTR, TK_OP };
typedef struct { u8 k; u8 raw; int line; str *s; val v; char op[4]; } tok;

static char  g_synmsg[160];
static int   g_synline;
static const char *g_syntype = "SyntaxError";

static void syntax_at(int line, const char *msg) {
    int i = 0; while (msg[i] && i < 150) { g_synmsg[i] = msg[i]; i++; } g_synmsg[i] = 0;
    g_synline = line; g_syntype = "SyntaxError";
    fatal(2);
}

static int is_id_start(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || (u8)c >= 0x80; }
static int is_id_char(int c) { return is_id_start(c) || (c >= '0' && c <= '9'); }
static int hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* process escape sequences of a string literal body */
static str *unescape(const char *s, int n, int raw, int line) {
    sb_t b = {0, 0, 0};
    if (raw) { sb_add(&b, s, n); return snew(b.p ? b.p : "", b.n); }
    for (int i = 0; i < n; i++) {
        char c = s[i];
        if (c != '\\' || i + 1 >= n) { sb_add(&b, &c, 1); continue; }
        i++;
        char e = s[i], r;
        switch (e) {
        case 'n': r = '\n'; break; case 't': r = '\t'; break; case 'r': r = '\r'; break;
        case '0': case '1': case '2': case '3': case '4': case '5': case '6': case '7': {
            int v = 0, k = 0;
            while (k < 3 && i < n && s[i] >= '0' && s[i] <= '7') { v = v * 8 + (s[i] - '0'); i++; k++; }
            i--; r = (char)v; break;
        }
        case 'a': r = 7; break; case 'b': r = 8; break; case 'f': r = 12; break; case 'v': r = 11; break;
        case '\\': r = '\\'; break; case '\'': r = '\''; break; case '"': r = '"'; break;
        case '\n': continue;
        case 'x': {
            if (i + 2 < n + 0 && hexval(s[i + 1]) >= 0 && hexval(s[i + 2]) >= 0) { r = (char)(hexval(s[i + 1]) * 16 + hexval(s[i + 2])); i += 2; }
            else { syntax_at(line, "invalid \\x escape"); r = 0; }
            break;
        }
        case 'u': case 'U': {
            int cnt = e == 'u' ? 4 : 8; u32 cp = 0;
            if (i + cnt >= n + 0 + 1) { syntax_at(line, "invalid \\u escape"); }
            for (int k = 1; k <= cnt && i + k < n; k++) { int h = hexval(s[i + k]); if (h < 0) syntax_at(line, "invalid \\u escape"); cp = cp * 16 + (u32)h; }
            i += cnt; r = (char)uni_to_1251(cp); break;
        }
        default: sb_lit(&b, "\\"); r = e; break;
        }
        sb_add(&b, &r, 1);
    }
    return snew(b.p ? b.p : "", b.n);
}

typedef struct { tok *a; int n, cap; } tokbuf;
static void tb_push(tokbuf *t, tok x) {
    if (t->n == t->cap) {
        int nc = t->cap ? t->cap * 2 : 256;
        tok *na = (tok *)amalloc(sizeof(tok) * (size_t)nc);
        if (t->n) memcpy(na, t->a, sizeof(tok) * (size_t)t->n);
        t->a = na; t->cap = nc;
    }
    t->a[t->n++] = x;
}

static const char *const ops3[] = { "**=", "//=", ">>=", "<<=", "...", 0 };
static const char *const ops2[] = { "**", "//", ">>", "<<", "<=", ">=", "==", "!=", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "->", ":=", 0 };

static tok *lex(const char *src, int n, int line0, int *ntok) {
    tokbuf tb = {0, 0, 0};
    int indents[64]; int ni = 1; indents[0] = 0;
    int depth = 0, line = line0, i = 0, at_line_start = 1;
    tok t;
#define MK(kind) do { memset(&t, 0, sizeof t); t.k = (kind); t.line = line; } while (0)
    while (i < n) {
        if (at_line_start && depth == 0) {
            int col = 0, j = i;
            while (j < n && (src[j] == ' ' || src[j] == '\t')) { col += src[j] == '\t' ? 8 - (col % 8) : 1; j++; }
            if (j >= n) { i = j; break; }
            if (src[j] == '\n') { i = j + 1; line++; continue; }
            if (src[j] == '#') { while (j < n && src[j] != '\n') j++; i = j < n ? j + 1 : j; line++; continue; }
            i = j;
            if (col > indents[ni - 1]) {
                if (ni >= 60) syntax_at(line, "too many indentation levels");
                indents[ni++] = col; MK(TK_INDENT); tb_push(&tb, t);
            } else {
                while (col < indents[ni - 1]) { ni--; MK(TK_DEDENT); tb_push(&tb, t); }
                if (col != indents[ni - 1]) { syntax_at(line, "unindent does not match any outer indentation level"); }
            }
            at_line_start = 0;
        }
        char c = src[i];
        if (c == ' ' || c == '\t') { i++; continue; }
        if (c == '#') { while (i < n && src[i] != '\n') i++; continue; }
        if (c == '\\' && i + 1 < n && src[i + 1] == '\n') { i += 2; line++; continue; }
        if (c == '\n') {
            i++;
            if (depth == 0) {
                if (tb.n && tb.a[tb.n - 1].k != TK_NL) { MK(TK_NL); tb_push(&tb, t); }
                at_line_start = 1;
            }
            line++;
            continue;
        }
        if (c >= '0' && c <= '9' || (c == '.' && i + 1 < n && src[i + 1] >= '0' && src[i + 1] <= '9')) {
            int j = i; MK(TK_NUM);
            if (c == '0' && j + 1 < n && (src[j + 1] == 'x' || src[j + 1] == 'X' || src[j + 1] == 'b' || src[j + 1] == 'B' || src[j + 1] == 'o' || src[j + 1] == 'O')) {
                int base = (src[j + 1] | 32) == 'x' ? 16 : (src[j + 1] | 32) == 'b' ? 2 : 8;
                j += 2; i64 v = 0;
                while (j < n && (hexval(src[j]) >= 0 || src[j] == '_')) { if (src[j] != '_') v = v * base + hexval(src[j]); j++; }
                t.v = vint(v);
            } else {
                int isf = 0; char buf[64]; int bl = 0;
                while (j < n && ((src[j] >= '0' && src[j] <= '9') || src[j] == '_')) { if (src[j] != '_' && bl < 60) buf[bl++] = src[j]; j++; }
                if (j < n && src[j] == '.' ) { isf = 1; if (bl < 60) buf[bl++] = '.'; j++; while (j < n && ((src[j] >= '0' && src[j] <= '9') || src[j] == '_')) { if (src[j] != '_' && bl < 60) buf[bl++] = src[j]; j++; } }
                if (j < n && (src[j] == 'e' || src[j] == 'E') && j + 1 < n && ((src[j + 1] >= '0' && src[j + 1] <= '9') || ((src[j + 1] == '+' || src[j + 1] == '-') && j + 2 < n && src[j + 2] >= '0' && src[j + 2] <= '9'))) {
                    isf = 1; if (bl < 60) buf[bl++] = 'e'; j++;
                    if (src[j] == '+' || src[j] == '-') { if (bl < 60) buf[bl++] = src[j]; j++; }
                    while (j < n && src[j] >= '0' && src[j] <= '9') { if (bl < 60) buf[bl++] = src[j]; j++; }
                }
                if (isf) t.v = vflt(parse_float(buf, bl));
                else {
                    i64 v = 0; int ovf = 0;
                    for (int q = 0; q < bl; q++) { i64 d = buf[q] - '0'; if (mul_ovf(v, 10, &v) || add_ovf(v, d, &v)) { ovf = 1; break; } }
                    if (ovf) t.v = vflt(parse_float(buf, bl)); else t.v = vint(v);
                }
            }
            if (j < n && is_id_start(src[j])) syntax_at(line, "invalid number literal");
            tb_push(&tb, t); i = j; continue;
        }
        if (is_id_start(c)) {
            int j = i;
            while (j < n && is_id_char(src[j])) j++;
            /* string prefix? */
            if (j < n && (src[j] == '"' || src[j] == '\'') && j - i <= 2) {
                int raw = 0, f = 0, ok = 1;
                for (int q = i; q < j; q++) { char p = src[q] | 32; if (p == 'r') raw = 1; else if (p == 'f') f = 1; else if (p != 'b' && p != 'u') ok = 0; }
                if (ok) {
                    char qc = src[j]; int trip = j + 2 < n && src[j + 1] == qc && src[j + 2] == qc;
                    int bs = j + (trip ? 3 : 1), be = bs, ln0 = line;
                    for (;;) {
                        if (be >= n) syntax_at(ln0, "unterminated string literal");
                        if (src[be] == '\\' && be + 1 < n) { if (src[be + 1] == '\n') line++; be += 2; continue; }
                        if (src[be] == '\n') { if (!trip) syntax_at(ln0, "unterminated string literal"); line++; }
                        if (src[be] == qc && (!trip || (be + 2 < n + 0 && src[be + 1] == qc && src[be + 2] == qc))) break;
                        be++;
                    }
                    MK(f ? TK_FSTR : TK_STR); t.line = ln0; t.raw = (u8)raw;
                    if (f) t.s = snew(src + bs, be - bs); else t.s = unescape(src + bs, be - bs, raw, ln0);
                    tb_push(&tb, t);
                    i = be + (trip ? 3 : 1);
                    continue;
                }
            }
            MK(TK_NAME); t.s = snew(src + i, j - i); tb_push(&tb, t); i = j; continue;
        }
        if (c == '"' || c == '\'') {
            char qc = c; int trip = i + 2 < n && src[i + 1] == qc && src[i + 2] == qc;
            int bs = i + (trip ? 3 : 1), be = bs, ln0 = line;
            for (;;) {
                if (be >= n) syntax_at(ln0, "unterminated string literal");
                if (src[be] == '\\' && be + 1 < n) { if (src[be + 1] == '\n') line++; be += 2; continue; }
                if (src[be] == '\n') { if (!trip) syntax_at(ln0, "unterminated string literal"); line++; }
                if (src[be] == qc && (!trip || (be + 2 < n + 0 && src[be + 1] == qc && src[be + 2] == qc))) break;
                be++;
            }
            MK(TK_STR); t.line = ln0; t.s = unescape(src + bs, be - bs, 0, ln0);
            tb_push(&tb, t);
            i = be + (trip ? 3 : 1);
            continue;
        }
        /* operators */
        MK(TK_OP);
        int found = 0;
        for (int q = 0; ops3[q] && !found; q++) if (i + 2 < n && src[i] == ops3[q][0] && src[i + 1] == ops3[q][1] && src[i + 2] == ops3[q][2]) { memcpy(t.op, ops3[q], 3); i += 3; found = 1; }
        for (int q = 0; ops2[q] && !found; q++) if (i + 1 < n && src[i] == ops2[q][0] && src[i + 1] == ops2[q][1]) { memcpy(t.op, ops2[q], 2); i += 2; found = 1; }
        if (!found) {
            const char *single = "+-*/%<>=()[]{},:.;@&|^~";
            int ok = 0; for (const char *p = single; *p; p++) if (*p == c) ok = 1;
            if (!ok) syntax_at(line, "invalid character in source");
            t.op[0] = c; i++;
            if (c == '(' || c == '[' || c == '{') depth++;
            else if ((c == ')' || c == ']' || c == '}') && depth > 0) depth--;
        }
        tb_push(&tb, t);
    }
    if (tb.n && tb.a[tb.n - 1].k != TK_NL) { MK(TK_NL); tb_push(&tb, t); }
    while (ni > 1) { ni--; MK(TK_DEDENT); tb_push(&tb, t); }
    MK(TK_EOF); tb_push(&tb, t);
    *ntok = tb.n;
    return tb.a;
#undef MK
}

/* ================================================================ AST */
enum {
    N_CONST, N_NAME, N_LIST, N_TUPLE, N_SET, N_DICT, N_BIN, N_UNARY, N_AND, N_OR, N_NOT, N_CMP, N_CMPOP, N_TERN,
    N_CALL, N_STAR, N_KWARG, N_DSTAR, N_ATTR, N_INDEX, N_SLICE, N_LAMBDA, N_LISTCOMP, N_SETCOMP, N_DICTCOMP,
    N_COMPFOR, N_COMPIF, N_FSTR, N_FMT, N_PARAM,
    N_EXPR, N_ASSIGN, N_AUG, N_IF, N_WHILE, N_FOR, N_DEF, N_CLASS, N_RETURN, N_PASS, N_BREAK, N_CONTINUE,
    N_GLOBAL, N_NONLOCAL, N_TRY, N_HANDLER, N_RAISE, N_ASSERT, N_DEL, N_IMPORT, N_FROM
};
enum { OP_ADD = 1, OP_SUB, OP_MUL, OP_DIV, OP_FDIV, OP_MOD, OP_POW, OP_LSH, OP_RSH, OP_AND, OP_OR, OP_XOR, OP_NEG, OP_POS, OP_INV,
       CMP_EQ, CMP_NE, CMP_LT, CMP_LE, CMP_GT, CMP_GE, CMP_IN, CMP_NOTIN, CMP_IS, CMP_ISNOT };

typedef struct node node;
struct node {
    u8 k; int line;
    node *a, *b, *c, *d, *next;
    val v; str *s; int n;
    node *glist;                /* N_DEF: names declared global/nonlocal in the body */
    node *nlist;
};

static node *mk(u8 k, int line) { node *x = (node *)amalloc(sizeof(node)); x->k = k; x->line = line; x->n = -1; return x; }

/* ================================================================ parser */
static tok *tk; static int tp, ntk;
static node *cur_def;                /* function being parsed (for global/nonlocal lists) */

static tok *T(void) { return &tk[tp]; }
static int isop(const char *o) { tok *t = T(); return t->k == TK_OP && t->op[0] == o[0] && t->op[1] == o[1] && (o[1] == 0 || t->op[2] == o[2]); }
static int iskw(const char *w) { tok *t = T(); return t->k == TK_NAME && seq(t->s->s, w); }
static void adv(void) { if (tp < ntk - 1) tp++; }
static int acc_op(const char *o) { if (isop(o)) { adv(); return 1; } return 0; }
static int acc_kw(const char *w) { if (iskw(w)) { adv(); return 1; } return 0; }
static void synerr(const char *m) { syntax_at(T()->line, m); }
static void exp_op(const char *o) { if (!acc_op(o)) { char b[64]; int k = 0; const char *p = "expected '"; while (*p) b[k++] = *p++; for (p = o; *p; ) b[k++] = *p++; b[k++] = '\''; b[k] = 0; synerr(b); } }
static void exp_kw(const char *w) { if (!acc_kw(w)) { char b[64]; int k = 0; const char *p = "expected '"; while (*p) b[k++] = *p++; for (p = w; *p; ) b[k++] = *p++; b[k++] = '\''; b[k] = 0; synerr(b); } }

static const char *const keywords[] = { "and", "as", "assert", "break", "class", "continue", "def", "del", "elif", "else", "except",
    "finally", "for", "from", "global", "if", "import", "in", "is", "lambda", "nonlocal", "not", "or", "pass", "raise", "return",
    "try", "while", "with", "yield", "async", "await", 0 };
static int is_keyword(const char *s) { for (int i = 0; keywords[i]; i++) if (seq(s, keywords[i])) return 1; return 0; }

static node *parse_test(void);
static node *parse_or(void);
static node *parse_bitor(void);
static node *parse_testlist(int allow_empty_tuple);
static node *parse_block(void);
static node *parse_stmt(void);

static void chk_depth(void) { if (stack_low()) synerr("too many nested parentheses / expressions"); }

static node *parse_name_node(void) {
    tok *t = T();
    if (t->k != TK_NAME || is_keyword(t->s->s)) synerr("invalid syntax");
    node *n = mk(N_NAME, t->line); n->s = t->s; adv(); return n;
}

static node *parse_fstring_text(const char *s, int n, int raw, int line);

static node *parse_expr_text(const char *s, int n, int line) {
    tok *sv_tk = tk; int sv_tp = tp, sv_n = ntk;
    int cnt; tok *sub = lex(s, n, line, &cnt);
    tk = sub; tp = 0; ntk = cnt;
    while (T()->k == TK_NL || T()->k == TK_INDENT) adv();
    node *e = parse_testlist(0);
    if (T()->k != TK_NL && T()->k != TK_EOF) synerr("invalid syntax in f-string expression");
    tk = sv_tk; tp = sv_tp; ntk = sv_n;
    return e;
}

static node *const_str_node(const char *s, int n, int line) {
    node *c = mk(N_CONST, line); c->v = vstr(s, n); return c;
}

static node *parse_fstring_text(const char *s, int n, int raw, int line) {
    node *head = 0, *tail = 0;
    sb_t lit = {0, 0, 0};
#define ADDPART(nd) do { node *_p = (nd); if (tail) tail->next = _p; else head = _p; tail = _p; } while (0)
#define FLUSH_LIT() do { if (lit.n) { str *u = unescape(lit.p, lit.n, raw, line); ADDPART(const_str_node(u->s, u->len, line)); lit.n = 0; } } while (0)
    for (int i = 0; i < n; i++) {
        char c = s[i];
        if (c == '{' && i + 1 < n && s[i + 1] == '{') { sb_lit(&lit, "{"); i++; continue; }
        if (c == '}' && i + 1 < n && s[i + 1] == '}') { sb_lit(&lit, "}"); i++; continue; }
        if (c == '}') syntax_at(line, "single '}' is not allowed in f-string");
        if (c != '{') { sb_add(&lit, &c, 1); if (c == '\\' && i + 1 < n && !raw) { sb_add(&lit, &s[i + 1], 1); i++; } continue; }
        FLUSH_LIT();
        int j = i + 1, depth = 0; char q = 0;
        int expr_end = -1, spec_start = -1, conv = 0, close = -1;
        for (; j < n; j++) {
            char d = s[j];
            if (q) { if (d == q) q = 0; continue; }
            if (d == '\'' || d == '"') { q = d; continue; }
            if (d == '(' || d == '[' || d == '{') { depth++; continue; }
            if ((d == ')' || d == ']') && depth > 0) { depth--; continue; }
            if (d == '}') { if (depth > 0) { depth--; continue; } close = j; break; }
            if (depth == 0 && d == '!' && j + 1 < n && s[j + 1] != '=' && expr_end < 0) { expr_end = j; conv = s[j + 1]; j++; continue; }
            if (depth == 0 && d == ':' && spec_start < 0) { if (expr_end < 0) expr_end = j; spec_start = j + 1;
                /* the spec may contain nested {...}: skip to matching close */
                int dd = 0; j++;
                for (; j < n; j++) { if (s[j] == '{') dd++; else if (s[j] == '}') { if (dd == 0) break; dd--; } }
                close = j; break;
            }
        }
        if (close < 0) syntax_at(line, "f-string: expecting '}'");
        if (expr_end < 0) expr_end = close;
        int es = i + 1, ee = expr_end;
        int debug = 0;
        { int k = ee; while (k > es && s[k - 1] == ' ') k--;
          if (k > es && s[k - 1] == '=' && !(k - 2 >= es && (s[k - 2] == '=' || s[k - 2] == '!' || s[k - 2] == '<' || s[k - 2] == '>'))) { debug = 1; ee = k - 1; } }
        if (debug) { sb_add(&lit, s + es, expr_end - es); FLUSH_LIT(); }
        node *f = mk(N_FMT, line);
        f->a = parse_expr_text(s + es, ee - es, line);
        f->n = conv ? conv : (debug ? 'r' : 0);
        if (spec_start >= 0) {
            int sl = close - spec_start;
            f->b = parse_fstring_text(s + spec_start, sl, 1, line);
        }
        ADDPART(f);
        i = close;
    }
    FLUSH_LIT();
#undef ADDPART
#undef FLUSH_LIT
    node *r = mk(N_FSTR, line); r->a = head; return r;
}

static node *parse_strings(void) {
    int line = T()->line;
    int any_f = 0;
    node *head = 0, *tail = 0;
    sb_t acc = {0, 0, 0};
    while (T()->k == TK_STR || T()->k == TK_FSTR) {
        tok *t = T();
        if (t->k == TK_STR) { sb_add(&acc, t->s->s, t->s->len); }
        else {
            any_f = 1;
            if (acc.n) { node *c = const_str_node(acc.p, acc.n, line); if (tail) tail->next = c; else head = c; tail = c; acc.n = 0; }
            node *f = parse_fstring_text(t->s->s, t->s->len, t->raw, t->line);
            for (node *p = f->a; p; ) { node *nx = p->next; p->next = 0; if (tail) tail->next = p; else head = p; tail = p; p = nx; }
        }
        adv();
    }
    if (!any_f) { node *c = mk(N_CONST, line); c->v = vstr_sb(&acc); return c; }
    if (acc.n) { node *c = const_str_node(acc.p, acc.n, line); if (tail) tail->next = c; else head = c; tail = c; }
    node *r = mk(N_FSTR, line); r->a = head; return r;
}

static node *parse_comp_clauses(void) {
    node *head = 0, *tail = 0;
    while (iskw("for") || iskw("if")) {
        node *c;
        if (acc_kw("for")) {
            c = mk(N_COMPFOR, T()->line);
            node *first = parse_bitor();
            if (isop(",")) {
                node *tp_ = mk(N_TUPLE, first->line); tp_->a = first; node *t2 = first;
                while (acc_op(",")) { if (iskw("in")) break; node *e = parse_bitor(); t2->next = e; t2 = e; }
                first = tp_;
            }
            c->a = first; exp_kw("in");
            c->b = parse_or();
        } else {
            adv(); c = mk(N_COMPIF, T()->line); c->a = parse_or();
        }
        if (tail) tail->next = c; else head = c; tail = c;
    }
    return head;
}

static node *parse_params(const char *close, int allow_annot) {
    node *head = 0, *tail = 0;
    while (!isop(close)) {
        node *p = mk(N_PARAM, T()->line);
        if (acc_op("**")) p->n = 2; else if (acc_op("*")) { p->n = 1; if (isop(",") || isop(close)) { adv(); if (isop(close)) break; continue; } } else p->n = 0;
        if (isop("/")) { adv(); acc_op(","); continue; }
        tok *t = T(); if (t->k != TK_NAME || is_keyword(t->s->s)) synerr("invalid parameter name");
        p->s = t->s; adv();
        if (allow_annot && acc_op(":")) parse_test();
        if (acc_op("=")) p->a = parse_test();
        if (tail) tail->next = p; else head = p; tail = p;
        if (!acc_op(",")) break;
    }
    return head;
}

static node *parse_args(node *call) {
    node *head = 0, *tail = 0;
    while (!isop(")")) {
        node *a;
        if (acc_op("**")) { a = mk(N_DSTAR, T()->line); a->a = parse_test(); }
        else if (acc_op("*")) { a = mk(N_STAR, T()->line); a->a = parse_test(); }
        else if (T()->k == TK_NAME && !is_keyword(T()->s->s) && tk[tp + 1].k == TK_OP && tk[tp + 1].op[0] == '=' && tk[tp + 1].op[1] == 0) {
            a = mk(N_KWARG, T()->line); a->s = T()->s; adv(); adv(); a->a = parse_test();
        } else {
            a = parse_test();
            if (iskw("for")) {   /* generator expression as an argument: evaluated eagerly into a list */
                node *g = mk(N_LISTCOMP, a->line); g->a = a; g->b = parse_comp_clauses(); a = g;
            }
        }
        if (tail) tail->next = a; else head = a; tail = a;
        if (!acc_op(",")) break;
    }
    (void)call;
    return head;
}

static node *parse_subscript(void) {
    int line = T()->line;
    node *lo = 0, *hi = 0, *st = 0;
    int is_slice = 0;
    if (!isop(":")) lo = parse_test();
    if (acc_op(":")) {
        is_slice = 1;
        if (!isop("]") && !isop(":") && !isop(",")) hi = parse_test();
        if (acc_op(":")) { if (!isop("]") && !isop(",")) st = parse_test(); }
    }
    if (!is_slice) return lo;
    node *s = mk(N_SLICE, line); s->a = lo; s->b = hi; s->c = st; return s;
}

static node *parse_atom(void) {
    tok *t = T(); int line = t->line;
    chk_depth();
    switch (t->k) {
    case TK_NUM: { node *c = mk(N_CONST, line); c->v = t->v; adv(); return c; }
    case TK_STR: case TK_FSTR: return parse_strings();
    case TK_NAME: {
        const char *s = t->s->s;
        if (seq(s, "None")) { adv(); node *c = mk(N_CONST, line); c->v = NONE_V; return c; }
        if (seq(s, "True")) { adv(); node *c = mk(N_CONST, line); c->v = vbool(1); return c; }
        if (seq(s, "False")) { adv(); node *c = mk(N_CONST, line); c->v = vbool(0); return c; }
        if (seq(s, "lambda")) {
            adv(); node *l = mk(N_LAMBDA, line);
            l->a = parse_params(":", 0); exp_op(":"); l->b = parse_test(); return l;
        }
        if (seq(s, "yield")) synerr("generators (yield) are not supported");
        return parse_name_node();
    }
    case TK_OP: {
        if (acc_op("(")) {
            if (acc_op(")")) { node *e = mk(N_TUPLE, line); return e; }
            node *first = parse_test();
            if (iskw("for")) {
                node *g = mk(N_LISTCOMP, line); g->a = first; g->b = parse_comp_clauses(); exp_op(")"); return g;
            }
            if (isop(",")) {
                node *tpl = mk(N_TUPLE, line); tpl->a = first; node *tl = first;
                while (acc_op(",")) { if (isop(")")) break; node *e = parse_test(); tl->next = e; tl = e; }
                exp_op(")"); return tpl;
            }
            exp_op(")");
            return first;
        }
        if (acc_op("[")) {
            node *l = mk(N_LIST, line);
            if (acc_op("]")) return l;
            node *first = parse_test();
            if (iskw("for")) { node *g = mk(N_LISTCOMP, line); g->a = first; g->b = parse_comp_clauses(); exp_op("]"); return g; }
            l->a = first; node *tl = first;
            while (acc_op(",")) { if (isop("]")) break; node *e = parse_test(); tl->next = e; tl = e; }
            exp_op("]"); return l;
        }
        if (acc_op("{")) {
            if (acc_op("}")) return mk(N_DICT, line);
            node *first = parse_test();
            if (acc_op(":")) {
                node *v = parse_test();
                if (iskw("for")) { node *g = mk(N_DICTCOMP, line); g->a = first; g->d = v; g->b = parse_comp_clauses(); exp_op("}"); return g; }
                node *d = mk(N_DICT, line); first->next = v; d->a = first; node *tl = v;
                while (acc_op(",")) {
                    if (isop("}")) break;
                    node *k = parse_test(); exp_op(":"); node *vv = parse_test();
                    tl->next = k; k->next = vv; tl = vv;
                }
                exp_op("}"); return d;
            }
            if (iskw("for")) { node *g = mk(N_SETCOMP, line); g->a = first; g->b = parse_comp_clauses(); exp_op("}"); return g; }
            node *s = mk(N_SET, line); s->a = first; node *tl = first;
            while (acc_op(",")) { if (isop("}")) break; node *e = parse_test(); tl->next = e; tl = e; }
            exp_op("}"); return s;
        }
        if (acc_op("...")) { node *c = mk(N_CONST, line); c->v = NONE_V; return c; }
        break;
    }
    default: break;
    }
    synerr("invalid syntax");
    return 0;
}

static node *parse_postfix(void) {
    node *e = parse_atom();
    for (;;) {
        int line = T()->line;
        if (acc_op("(")) {
            node *c = mk(N_CALL, line); c->a = e; c->b = parse_args(c); exp_op(")"); e = c;
        } else if (acc_op("[")) {
            node *ix = mk(N_INDEX, line); ix->a = e;
            node *first = parse_subscript();
            if (isop(",")) {
                node *tpl = mk(N_TUPLE, line); tpl->a = first; node *tl = first;
                while (acc_op(",")) { if (isop("]")) break; node *s = parse_subscript(); tl->next = s; tl = s; }
                first = tpl;
            }
            ix->b = first; exp_op("]"); e = ix;
        } else if (acc_op(".")) {
            tok *t = T(); if (t->k != TK_NAME) synerr("invalid syntax");
            node *at = mk(N_ATTR, line); at->a = e; at->s = t->s; adv(); e = at;
        } else break;
    }
    return e;
}

static node *parse_factor(void);
static node *parse_power(void) {
    node *b = parse_postfix();
    if (isop("**")) { int line = T()->line; adv(); node *r = parse_factor(); node *n = mk(N_BIN, line); n->n = OP_POW; n->a = b; n->b = r; return n; }
    return b;
}
static node *parse_factor(void) {
    chk_depth();
    int line = T()->line;
    if (isop("-") || isop("+") || isop("~")) {
        int op = T()->op[0] == '-' ? OP_NEG : T()->op[0] == '+' ? OP_POS : OP_INV;
        adv(); node *u = mk(N_UNARY, line); u->n = op; u->a = parse_factor(); return u;
    }
    return parse_power();
}
static node *bin(int op, node *a, node *b, int line) { node *n = mk(N_BIN, line); n->n = op; n->a = a; n->b = b; return n; }
static node *parse_term(void) {
    node *l = parse_factor();
    for (;;) {
        int line = T()->line, op = 0;
        if (isop("*")) op = OP_MUL; else if (isop("/")) op = OP_DIV; else if (isop("//")) op = OP_FDIV; else if (isop("%")) op = OP_MOD;
        else if (isop("@")) synerr("matrix multiplication is not supported"); else break;
        adv(); l = bin(op, l, parse_factor(), line);
    }
    return l;
}
static node *parse_arith(void) {
    node *l = parse_term();
    for (;;) {
        int line = T()->line, op = 0;
        if (isop("+")) op = OP_ADD; else if (isop("-")) op = OP_SUB; else break;
        adv(); l = bin(op, l, parse_term(), line);
    }
    return l;
}
static node *parse_shift(void) {
    node *l = parse_arith();
    for (;;) {
        int line = T()->line, op = 0;
        if (isop("<<")) op = OP_LSH; else if (isop(">>")) op = OP_RSH; else break;
        adv(); l = bin(op, l, parse_arith(), line);
    }
    return l;
}
static node *parse_bitand(void) { node *l = parse_shift(); while (isop("&")) { int line = T()->line; adv(); l = bin(OP_AND, l, parse_shift(), line); } return l; }
static node *parse_bitxor(void) { node *l = parse_bitand(); while (isop("^")) { int line = T()->line; adv(); l = bin(OP_XOR, l, parse_bitand(), line); } return l; }
static node *parse_bitor(void) { node *l = parse_bitxor(); while (isop("|")) { int line = T()->line; adv(); l = bin(OP_OR, l, parse_bitxor(), line); } return l; }

static int cmp_op_here(void) {
    if (isop("==")) return CMP_EQ; if (isop("!=")) return CMP_NE; if (isop("<=")) return CMP_LE; if (isop(">=")) return CMP_GE;
    if (isop("<")) return CMP_LT; if (isop(">")) return CMP_GT;
    if (iskw("in")) return CMP_IN;
    if (iskw("is")) return CMP_IS;
    if (iskw("not") && tk[tp + 1].k == TK_NAME && seq(tk[tp + 1].s->s, "in")) return CMP_NOTIN;
    return 0;
}
static node *parse_comparison(void) {
    node *l = parse_bitor();
    int op = cmp_op_here();
    if (!op) return l;
    node *c = mk(N_CMP, l->line); c->a = l; node *tl = 0;
    while ((op = cmp_op_here())) {
        int line = T()->line;
        if (op == CMP_NOTIN) { adv(); adv(); }
        else if (op == CMP_IS) { adv(); if (acc_kw("not")) op = CMP_ISNOT; }
        else adv();
        node *co = mk(N_CMPOP, line); co->n = op; co->a = parse_bitor();
        if (tl) tl->next = co; else c->b = co; tl = co;
    }
    return c;
}
static node *parse_not(void) {
    if (iskw("not")) { int line = T()->line; adv(); node *n = mk(N_NOT, line); n->a = parse_not(); return n; }
    return parse_comparison();
}
static node *parse_and(void) {
    node *l = parse_not();
    while (iskw("and")) { int line = T()->line; adv(); node *n = mk(N_AND, line); n->a = l; n->b = parse_not(); l = n; }
    return l;
}
static node *parse_or(void) {
    node *l = parse_and();
    while (iskw("or")) { int line = T()->line; adv(); node *n = mk(N_OR, line); n->a = l; n->b = parse_and(); l = n; }
    return l;
}
static node *parse_test(void) {
    chk_depth();
    node *e = parse_or();
    if (iskw("if")) {
        int line = T()->line; adv();
        node *t = mk(N_TERN, line); t->b = e; t->a = parse_or(); exp_kw("else"); t->c = parse_test(); return t;
    }
    return e;
}
/* expression list; a trailing/inner comma makes a tuple */
static node *parse_test_or_star(void) {
    if (isop("*")) { int line = T()->line; adv(); node *st = mk(N_STAR, line); st->a = parse_bitor(); return st; }
    return parse_test();
}
static node *parse_testlist(int allow_star) {
    (void)allow_star;
    node *first = parse_test_or_star();
    if (!isop(",")) return first;
    node *tpl = mk(N_TUPLE, first->line); tpl->a = first; node *tl = first;
    while (acc_op(",")) {
        if (T()->k == TK_NL || isop("=") || isop(")") || isop(";") || isop(":") || T()->k == TK_EOF) break;
        node *e = parse_test_or_star(); tl->next = e; tl = e;
    }
    return tpl;
}

/* ---------------------------------------------------------------- statements */
static node *parse_simple_stmt(void);

static node *parse_suite(void) {      /* after ':' */
    node *head = 0, *tail = 0;
    if (T()->k == TK_NL) {
        adv();
        if (T()->k != TK_INDENT) synerr("expected an indented block");
        adv();
        while (T()->k != TK_DEDENT && T()->k != TK_EOF) {
            node *s = parse_stmt();
            while (s) { node *nx = s->next; s->next = 0; if (tail) tail->next = s; else head = s; tail = s; s = nx; }
        }
        if (T()->k == TK_DEDENT) adv();
    } else {
        node *s = parse_simple_stmt();
        while (s) { node *nx = s->next; s->next = 0; if (tail) tail->next = s; else head = s; tail = s; s = nx; }
    }
    return head;
}

static int add_name_list(node **list, tok *t) {
    node *nm = mk(N_NAME, t->line); nm->s = t->s;
    nm->next = *list; *list = nm; return 1;
}

static node *parse_simple_one(void) {
    int line = T()->line;
    tok *t = T();
    if (t->k == TK_NAME) {
        const char *s = t->s->s;
        if (seq(s, "pass")) { adv(); return mk(N_PASS, line); }
        if (seq(s, "break")) { adv(); return mk(N_BREAK, line); }
        if (seq(s, "continue")) { adv(); return mk(N_CONTINUE, line); }
        if (seq(s, "return")) {
            adv(); node *r = mk(N_RETURN, line);
            if (T()->k != TK_NL && !isop(";") && T()->k != TK_EOF) r->a = parse_testlist(0);
            return r;
        }
        if (seq(s, "global") || seq(s, "nonlocal")) {
            int g = seq(s, "global"); adv();
            node *st = mk(g ? N_GLOBAL : N_NONLOCAL, line);
            for (;;) {
                tok *nt = T(); if (nt->k != TK_NAME) synerr("invalid syntax");
                if (cur_def) add_name_list(g ? &cur_def->glist : &cur_def->nlist, nt);
                else if (!g) syntax_at(line, "nonlocal declaration not allowed at module level");
                adv();
                if (!acc_op(",")) break;
            }
            return st;
        }
        if (seq(s, "raise")) {
            adv(); node *r = mk(N_RAISE, line);
            if (T()->k != TK_NL && !isop(";") && T()->k != TK_EOF) { r->a = parse_test(); if (acc_kw("from")) r->b = parse_test(); }
            return r;
        }
        if (seq(s, "assert")) {
            adv(); node *a = mk(N_ASSERT, line); a->a = parse_test(); if (acc_op(",")) a->b = parse_test(); return a;
        }
        if (seq(s, "del")) {
            adv(); node *d = mk(N_DEL, line); d->a = parse_testlist(0); return d;
        }
        if (seq(s, "import")) {
            adv(); node *head = 0, *tail = 0;
            for (;;) {
                tok *m = T(); if (m->k != TK_NAME) synerr("invalid syntax");
                node *im = mk(N_IMPORT, line); im->s = m->s; adv();
                while (acc_op(".")) { adv(); }
                if (acc_kw("as")) { tok *al = T(); if (al->k != TK_NAME) synerr("invalid syntax"); im->v = vp(T_STR, al->s); adv(); }
                if (tail) tail->next = im; else head = im; tail = im;
                if (!acc_op(",")) break;
            }
            return head;
        }
        if (seq(s, "from")) {
            adv(); tok *m = T(); if (m->k != TK_NAME) synerr("invalid syntax");
            node *f = mk(N_FROM, line); f->s = m->s; adv();
            exp_kw("import");
            if (acc_op("*")) { f->n = 1; return f; }
            int paren = acc_op("(");
            node *tl = 0;
            for (;;) {
                if (paren && isop(")")) break;
                tok *nm = T(); if (nm->k != TK_NAME) synerr("invalid syntax");
                node *x = mk(N_NAME, line); x->s = nm->s; adv();
                if (acc_kw("as")) { tok *al = T(); if (al->k != TK_NAME) synerr("invalid syntax"); x->v = vp(T_STR, al->s); adv(); }
                if (tl) tl->next = x; else f->a = x; tl = x;
                if (!acc_op(",")) break;
            }
            if (paren) exp_op(")");
            return f;
        }
        if (seq(s, "yield") || seq(s, "async") || seq(s, "await")) synerr("generators and async are not supported");
        if (seq(s, "with")) synerr("'with' is not supported");
    }
    /* expression statement / assignment */
    node *first = parse_testlist(0);
    if (isop(":") ) {          /* variable annotation:  x: int = 5 */
        adv(); parse_test();
        if (acc_op("=")) { node *a = mk(N_ASSIGN, line); a->a = first; a->b = parse_testlist(0); return a; }
        return mk(N_PASS, line);
    }
    if (isop("=")) {
        node *as = mk(N_ASSIGN, line); node *tl = first; as->a = first;
        node *val_ = 0;
        while (acc_op("=")) {
            node *nx = parse_testlist(0);
            if (isop("=")) { tl->next = nx; tl = nx; } else val_ = nx;
        }
        as->b = val_;
        return as;
    }
    {
        static const char *const augs[] = { "+=", "-=", "*=", "/=", "//=", "%=", "**=", "<<=", ">>=", "&=", "|=", "^=", 0 };
        static const int augop[] = { OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_FDIV, OP_MOD, OP_POW, OP_LSH, OP_RSH, OP_AND, OP_OR, OP_XOR };
        for (int i = 0; augs[i]; i++) if (isop(augs[i])) {
            adv(); node *a = mk(N_AUG, line); a->n = augop[i]; a->a = first; a->b = parse_testlist(0); return a;
        }
    }
    node *e = mk(N_EXPR, line); e->a = first; return e;
}

static node *parse_simple_stmt(void) {
    node *head = 0, *tail = 0;
    for (;;) {
        node *s = parse_simple_one();
        while (s) { node *nx = s->next; s->next = 0; if (tail) tail->next = s; else head = s; tail = s; s = nx; }
        if (acc_op(";")) { if (T()->k == TK_NL || T()->k == TK_EOF) break; continue; }
        break;
    }
    if (T()->k == TK_NL) adv();
    else if (T()->k != TK_EOF && T()->k != TK_DEDENT) synerr("invalid syntax");
    return head;
}

static node *parse_stmt(void) {
    tok *t = T(); int line = t->line;
    chk_depth();
    if (t->k == TK_NL) { adv(); return 0; }
    if (t->k == TK_INDENT) synerr("unexpected indent");
    if (t->k == TK_OP && t->op[0] == '@') synerr("decorators are not supported");
    if (t->k == TK_NAME) {
        const char *s = t->s->s;
        if (seq(s, "if")) {
            adv(); node *n = mk(N_IF, line); n->a = parse_test(); exp_op(":"); n->b = parse_suite();
            node *cur = n;
            for (;;) {
                if (iskw("elif")) {
                    int l2 = T()->line; adv(); node *e = mk(N_IF, l2); e->a = parse_test(); exp_op(":"); e->b = parse_suite();
                    cur->c = e; cur = e;
                } else if (iskw("else")) { adv(); exp_op(":"); cur->c = parse_suite(); break; }
                else break;
            }
            return n;
        }
        if (seq(s, "while")) {
            adv(); node *n = mk(N_WHILE, line); n->a = parse_test(); exp_op(":"); n->b = parse_suite();
            if (iskw("else")) { adv(); exp_op(":"); n->c = parse_suite(); }
            return n;
        }
        if (seq(s, "for")) {
            adv(); node *n = mk(N_FOR, line);
            node *first = parse_bitor();
            if (isop(",")) {
                node *tpl = mk(N_TUPLE, first->line); tpl->a = first; node *tl = first;
                while (acc_op(",")) { if (iskw("in")) break; node *e = parse_bitor(); tl->next = e; tl = e; }
                first = tpl;
            }
            n->a = first; exp_kw("in"); n->b = parse_testlist(0); exp_op(":"); n->c = parse_suite();
            if (iskw("else")) { adv(); exp_op(":"); n->d = parse_suite(); }
            return n;
        }
        if (seq(s, "def")) {
            adv(); node *n = mk(N_DEF, line);
            tok *nm = T(); if (nm->k != TK_NAME) synerr("invalid syntax");
            n->s = nm->s; adv(); exp_op("(");
            n->a = parse_params(")", 1); exp_op(")");
            if (acc_op("->")) parse_test();
            exp_op(":");
            node *sv = cur_def; cur_def = n;
            n->b = parse_suite();
            cur_def = sv;
            return n;
        }
        if (seq(s, "class")) {
            adv(); node *n = mk(N_CLASS, line);
            tok *nm = T(); if (nm->k != TK_NAME) synerr("invalid syntax");
            n->s = nm->s; adv();
            if (acc_op("(")) {
                node *tl = 0;
                while (!isop(")")) { node *b = parse_test(); if (tl) tl->next = b; else n->a = b; tl = b; if (!acc_op(",")) break; }
                exp_op(")");
            }
            exp_op(":");
            node *sv = cur_def; cur_def = 0;
            n->b = parse_suite();
            cur_def = sv;
            return n;
        }
        if (seq(s, "try")) {
            adv(); exp_op(":"); node *n = mk(N_TRY, line); n->a = parse_suite();
            node *tl = 0;
            while (iskw("except")) {
                int l2 = T()->line; adv(); node *h = mk(N_HANDLER, l2);
                if (!isop(":")) {
                    h->a = parse_test();
                    if (acc_kw("as")) { tok *nm = T(); if (nm->k != TK_NAME) synerr("invalid syntax"); h->s = nm->s; adv(); }
                }
                exp_op(":"); h->b = parse_suite();
                if (tl) tl->next = h; else n->b = h; tl = h;
            }
            if (iskw("else")) { adv(); exp_op(":"); n->c = parse_suite(); }
            if (iskw("finally")) { adv(); exp_op(":"); n->d = parse_suite(); }
            if (!n->b && !n->d) syntax_at(line, "expected 'except' or 'finally' block");
            return n;
        }
        if (seq(s, "elif") || seq(s, "else") || seq(s, "except") || seq(s, "finally")) synerr("invalid syntax");
    }
    return parse_simple_stmt();
}

static node *parse_program(const char *src, int n) {
    int cnt;
    tk = lex(src, n, 1, &cnt); tp = 0; ntk = cnt; cur_def = 0;
    node *head = 0, *tail = 0;
    while (T()->k != TK_EOF) {
        if (T()->k == TK_DEDENT) { adv(); continue; }
        node *s = parse_stmt();
        while (s) { node *nx = s->next; s->next = 0; if (tail) tail->next = s; else head = s; tail = s; s = nx; }
    }
    return head;
}

/* ================================================================ runtime structures */
typedef struct env {
    dict *vars;                       /* module / class scope: hashed. NULL for function scopes (slots below) */
    struct env *parent, *glob;
    node *def; u8 is_class, captured;
    cls *owner; val self;             /* for super() */
    int n, cap; str **names; val *vals;
    str *nm0[8]; val v0[8];
    struct env *nextfree;
} env;
typedef struct { node *def; env *clo; val *defs; int np; str *name; cls *owner; } func;

static env *g_glob;               /* module environment */
static env *g_cur;                /* environment of the running function (for super()) */
static int  g_depth;
static u32  g_steps;
static val  g_ret;                /* value of the last 'return' */
static int  g_exit_code;
#define MAX_TB 12
static struct { int line; str *fn; } g_tb[MAX_TB];
static const char *g_fname = "<stdin>";

static env *g_free_env;
static env *env_new(env *parent, node *def, int hashed) {
    env *e = g_free_env;
    if (e) { g_free_env = e->nextfree; memset(e, 0, sizeof *e); }
    else e = (env *)amalloc(sizeof(env));
    e->parent = parent; e->glob = parent ? parent->glob : e; e->def = def;
    if (hashed) e->vars = dnew(); else { e->names = e->nm0; e->vals = e->v0; e->cap = 8; }
    return e;
}
static void env_release(env *e) { if (!e->captured && !e->vars) { e->nextfree = g_free_env; g_free_env = e; } }
static void env_capture(env *e) { for (; e && !e->captured; e = e->parent) e->captured = 1; }

static int name_eq(str *a, str *b) { return a == b || (a->len == b->len && !(a->h && b->h && a->h != b->h) && memcmp(a->s, b->s, (size_t)a->len) == 0); }
static val *env_local(env *e, str *name) {
    if (e->vars) return dgets(e->vars, name);
    for (int i = 0; i < e->n; i++) if (name_eq(e->names[i], name)) return &e->vals[i];
    return 0;
}
static void env_set_local(env *e, str *name, val v) {
    if (e->vars) { dset_s(e->vars, name, v); return; }
    for (int i = 0; i < e->n; i++) if (name_eq(e->names[i], name)) { e->vals[i] = v; return; }
    if (e->n == e->cap) {
        int nc = e->cap * 2;
        str **nn = (str **)amalloc(sizeof(str *) * (size_t)nc); val *nv = (val *)amalloc(sizeof(val) * (size_t)nc);
        memcpy(nn, e->names, sizeof(str *) * (size_t)e->n); memcpy(nv, e->vals, sizeof(val) * (size_t)e->n);
        e->names = nn; e->vals = nv; e->cap = nc;
    }
    e->names[e->n] = name; e->vals[e->n] = v; e->n++;
}
static int in_nlist(node *l, str *s) { for (; l; l = l->next) if (name_eq(l->s, s)) return 1; return 0; }

static val *lookup(env *e, str *name) {
    for (env *x = e; x; x = x->parent) {
        if (x->is_class && x != e) continue;
        val *r = env_local(x, name);
        if (r) return r;
    }
    return dgets(g_builtins, name);
}
static void assign_name(env *e, str *name, val v) {
    if (e->def) {
        if (e->def->glist && in_nlist(e->def->glist, name)) { dset_s(e->glob->vars, name, v); return; }
        if (e->def->nlist && in_nlist(e->def->nlist, name)) {
            for (env *x = e->parent; x; x = x->parent) { if (x->is_class) continue; val *r = env_local(x, name); if (r) { *r = v; return; } }
        }
    }
    env_set_local(e, name, v);
}

/* ================================================================ printing */
static int write_val(val v, int repr);

static void write_repr_str(str *s) {
    char q = '\'';
    int hs = 0, hd = 0;
    for (int i = 0; i < s->len; i++) { if (s->s[i] == '\'') hs = 1; if (s->s[i] == '"') hd = 1; }
    if (hs && !hd) q = '"';
    emit(&q, 1);
    for (int i = 0; i < s->len; i++) {
        char c = s->s[i];
        if (c == q || c == '\\') { char b[2] = {'\\', c}; emit(b, 2); }
        else if (c == '\n') emits("\\n"); else if (c == '\t') emits("\\t"); else if (c == '\r') emits("\\r");
        else if ((u8)c < 32 || c == 127) { const char *h = "0123456789abcdef"; char b[4] = {'\\', 'x', h[(c >> 4) & 15], h[c & 15]}; emit(b, 4); }
        else emit(&c, 1);
    }
    emit(&q, 1);
}

static int exc_message(val e, sb_t *out);

static int write_val(val v, int repr) {
    char buf[64];
    if (stack_low()) { emits("..."); return 0; }
    switch (v.t) {
    case T_NONE: emits("None"); return 0;
    case T_BOOL: emits(v.i ? "True" : "False"); return 0;
    case T_INT: { int n = fmt_i64(v.i, buf); emit(buf, n); return 0; }
    case T_FLOAT: { int n = fmt_double(v.d, buf); emit(buf, n); return 0; }
    case T_STR: if (repr) write_repr_str(STR(v)); else emit(STR(v)->s, STR(v)->len); return 0;
    case T_LIST: case T_TUPLE: {
        list *l = LST(v); int tup = v.t == T_TUPLE;
        emits(tup ? "(" : "[");
        for (int i = 0; i < l->n; i++) { if (i) emits(", "); if (write_val(l->a[i], 1)) return -1; }
        if (tup && l->n == 1) emits(",");
        emits(tup ? ")" : "]"); return 0;
    }
    case T_DICT: {
        dict *d = DCT(v); int first = 1; emits("{");
        for (int i = 0; i < d->used; i++) {
            if (d->k[i].t == T_ERR) continue;
            if (!first) emits(", "); first = 0;
            if (write_val(d->k[i], 1)) return -1; emits(": "); if (write_val(d->v[i], 1)) return -1;
        }
        emits("}"); return 0;
    }
    case T_SET: {
        dict *d = DCT(v); int first = 1;
        if (!d->live) { emits("set()"); return 0; }
        emits("{");
        for (int i = 0; i < d->used; i++) {
            if (d->k[i].t == T_ERR) continue;
            if (!first) emits(", "); first = 0;
            if (write_val(d->k[i], 1)) return -1;
        }
        emits("}"); return 0;
    }
    case T_RANGE: {
        range_t *r = (range_t *)v.p; emits("range(");
        int n = fmt_i64(r->a, buf); emit(buf, n); emits(", "); n = fmt_i64(r->b, buf); emit(buf, n);
        if (r->c != 1) { emits(", "); n = fmt_i64(r->c, buf); emit(buf, n); }
        emits(")"); return 0;
    }
    case T_FUNC: { func *f = (func *)v.p; emits("<function "); emits(f->name ? f->name->s : "<lambda>"); emits(">"); return 0; }
    case T_BUILTIN: emits("<built-in function>"); return 0;
    case T_BMETH: case T_UMETH: emits("<bound method>"); return 0;
    case T_CLASS: emits("<class '"); emits(((cls *)v.p)->name->s); emits("'>"); return 0;
    case T_MODULE: emits("<module>"); return 0;
    case T_INST: {
        inst *o = (inst *)v.p;
        val *m = cls_lookup(o->c, repr ? S_repr : S_str);
        if (!m && !repr) m = cls_lookup(o->c, S_repr);
        if (m && m->t == T_FUNC) {
            val args[1] = { v };
            val r = call_val(*m, args, 1, 0, 0, 0);
            if (IS_ERR(r)) return -1;
            if (r.t != T_STR) { raise_(C_TypeError, "__str__ returned non-string"); return -1; }
            emit(STR(r)->s, STR(r)->len); return 0;
        }
        if (cls_sub(o->c, C_BaseException)) {
            sb_t sb = {0, 0, 0};
            if (exc_message(v, &sb)) return -1;
            if (repr) {
                emits(o->c->name->s); emits("(");
                val *a = dgets(o->attrs, S_args);
                if (a && a->t == T_TUPLE) for (int i = 0; i < LST(*a)->n; i++) { if (i) emits(", "); if (write_val(LST(*a)->a[i], 1)) return -1; }
                emits(")");
            } else if (sb.n) emit(sb.p, sb.n);
            return 0;
        }
        emits("<"); emits(o->c->name->s); emits(" object>"); return 0;
    }
    case T_ERR: return -1;
    }
    emits("<?>"); return 0;
}

static val to_str_val(val v, int repr) {
    if (v.t == T_STR && !repr) return v;
    if (v.t == T_INT) { char b[32]; int n = fmt_i64(v.i, b); return vstr(b, n); }
    if (v.t == T_FLOAT) { char b[48]; int n = fmt_double(v.d, b); return vstr(b, n); }
    sb_t sb = {0, 0, 0}; sb_t *sv = g_cap; g_cap = &sb;
    int r = write_val(v, repr);
    g_cap = sv;
    if (r) return ERRV;
    return vstr_sb(&sb);
}

static int exc_message(val e, sb_t *out) {       /* str(exception) */
    val *a = dgets(((inst *)e.p)->attrs, S_args);
    if (!a || a->t != T_TUPLE || LST(*a)->n == 0) return 0;
    list *l = LST(*a);
    sb_t *sv = g_cap; g_cap = out; int r;
    if (l->n == 1) r = write_val(l->a[0], cls_sub(cls_of(e), C_KeyError)); else r = write_val(*a, 1);
    g_cap = sv;
    return r;
}

static int truthy_inst(val v) {
    inst *o = (inst *)v.p;
    val *m = cls_lookup(o->c, S_bool);
    if (m) { val a[1] = { v }; val r = call_val(*m, a, 1, 0, 0, 0); return IS_ERR(r) ? 1 : truthy(r); }
    m = cls_lookup(o->c, S_len);
    if (m) { val a[1] = { v }; val r = call_val(*m, a, 1, 0, 0, 0); return IS_ERR(r) ? 1 : truthy(r); }
    return 1;
}

/* ================================================================ iteration */
typedef struct { u8 kind; val src; i64 i, stop, step; val itobj; } iter_t;
enum { IT_LIST, IT_STR, IT_DICT, IT_RANGE, IT_INST };

static val iter_init(iter_t *it, val v) {
    it->src = v; it->i = 0;
    switch (v.t) {
    case T_LIST: case T_TUPLE: it->kind = IT_LIST; return NONE_V;
    case T_STR: it->kind = IT_STR; return NONE_V;
    case T_DICT: case T_SET: it->kind = IT_DICT; return NONE_V;
    case T_RANGE: { range_t *r = (range_t *)v.p; it->kind = IT_RANGE; it->i = r->a; it->stop = r->b; it->step = r->c; return NONE_V; }
    case T_INST: {
        val *m = cls_lookup(((inst *)v.p)->c, S_iter);
        if (!m) break;
        val a[1] = { v }; val r = call_val(*m, a, 1, 0, 0, 0);
        if (IS_ERR(r)) return r;
        if (r.t != T_INST) return iter_init(it, r);
        it->kind = IT_INST; it->itobj = r; return NONE_V;
    }
    }
    return raise3(C_TypeError, "'", type_name(v), "' object is not iterable");
}
/* 1 = got value, 0 = finished, -1 = error */
static int iter_next(iter_t *it, val *out) {
    switch (it->kind) {
    case IT_LIST: { list *l = LST(it->src); if (it->i >= l->n) return 0; *out = l->a[it->i++]; return 1; }
    case IT_STR: { str *s = STR(it->src); if (it->i >= s->len) return 0; *out = vstr(&s->s[it->i], 1); it->i++; return 1; }
    case IT_DICT: {
        dict *d = DCT(it->src);
        while (it->i < d->used && d->k[it->i].t == T_ERR) it->i++;
        if (it->i >= d->used) return 0;
        *out = d->k[it->i++]; return 1;
    }
    case IT_RANGE:
        if (it->step > 0 ? it->i >= it->stop : it->i <= it->stop) return 0;
        *out = vint(it->i); it->i += it->step; return 1;
    case IT_INST: {
        val *m = cls_lookup(cls_of(it->itobj), S_next);
        if (!m) { raise_(C_TypeError, "iterator has no __next__"); return -1; }
        val a[1] = { it->itobj }; val r = call_val(*m, a, 1, 0, 0, 0);
        if (IS_ERR(r)) {
            if (g_exc.t == T_INST && cls_sub(cls_of(g_exc), C_StopIteration)) return 0;
            return -1;
        }
        *out = r; return 1;
    }
    }
    return 0;
}

static val to_list_val(val v);
static val to_seq_val(val v) { return (v.t == T_LIST || v.t == T_TUPLE) ? v : to_list_val(v); }   /* no copy: result must not be modified */

static val to_list_val(val v) {          /* iterable -> new list, or ERRV */
    if (v.t == T_LIST) { list *l = lnew(LST(v)->n); for (int i = 0; i < LST(v)->n; i++) lpush(l, LST(v)->a[i]); return vlist(l); }
    iter_t it; val e = iter_init(&it, v); if (IS_ERR(e)) return e;
    list *l = lnew(8); val x; int r;
    while ((r = iter_next(&it, &x)) > 0) lpush(l, x);
    if (r < 0) return ERRV;
    return vlist(l);
}

static val range_len_val(range_t *r) {
    if (r->c > 0 ? r->a >= r->b : r->a <= r->b) return vint(0);
    i64 d = r->c > 0 ? r->b - r->a : r->a - r->b, s = r->c > 0 ? r->c : -r->c, q;
    idivmod(d + s - 1, s, &q, 0);
    return vint(q);
}

/* ================================================================ misc helpers */
static val new_dict_val(void) { return vp(T_DICT, dnew()); }

static val need_int(val v, i64 *out, const char *what) {
    if (is_int(v)) { *out = v.i; return NONE_V; }
    return raise3(C_TypeError, "'", type_name(v), what);
}

static int norm_index(i64 i, int n) { if (i < 0) i += n; return (i < 0 || i >= n) ? -1 : (int)i; }

static val slice_obj(val o, val lo, val hi, val st) {
    i64 step = 1;
    if (st.t != T_NONE) { if (!is_int(st)) return raise_(C_TypeError, "slice indices must be integers or None"); step = st.i; }
    if (step == 0) return raise_(C_ValueError, "slice step cannot be zero");
    int n = o.t == T_STR ? STR(o)->len : LST(o)->n;
    i64 a, b;
    if (lo.t != T_NONE && !is_int(lo)) return raise_(C_TypeError, "slice indices must be integers or None");
    if (hi.t != T_NONE && !is_int(hi)) return raise_(C_TypeError, "slice indices must be integers or None");
    if (step > 0) {
        a = lo.t == T_NONE ? 0 : lo.i; b = hi.t == T_NONE ? n : hi.i;
        if (a < 0) { a += n; if (a < 0) a = 0; } if (a > n) a = n;
        if (b < 0) { b += n; if (b < 0) b = 0; } if (b > n) b = n;
    } else {
        a = lo.t == T_NONE ? n - 1 : lo.i; b = hi.t == T_NONE ? -1 : hi.i;
        if (lo.t != T_NONE) { if (a < 0) { a += n; if (a < 0) a = -1; } if (a >= n) a = n - 1; }
        if (hi.t != T_NONE) { if (b < 0) { b += n; if (b < 0) b = -1; } if (b >= n) b = n - 1; }
    }
    if (o.t == T_STR) {
        sb_t sb = {0, 0, 0}; str *s = STR(o);
        if (step > 0) { if (step == 1 && a < b) sb_add(&sb, s->s + a, (int)(b - a)); else for (i64 i = a; i < b; i += step) sb_add(&sb, &s->s[i], 1); }
        else for (i64 i = a; i > b; i += step) sb_add(&sb, &s->s[i], 1);
        return vstr_sb(&sb);
    }
    list *r = lnew(8), *s = LST(o);
    if (step > 0) for (i64 i = a; i < b; i += step) lpush(r, s->a[i]);
    else for (i64 i = a; i > b; i += step) lpush(r, s->a[i]);
    return o.t == T_TUPLE ? vtuple(r) : vlist(r);
}

/* ================================================================ number formatting (format spec mini-language) */
static void fmt_exp(double x, int prec, int upper, char *out) {
    int k = 0;
    union { double d; u32 w[2]; } u; u.d = x; int neg = (u.w[1] >> 31) != 0; if (neg) { x = -x; out[k++] = '-'; }
    int e10 = 0; u64 mant = 0;
    if (x == 0) { mant = 0; }
    else {
        char dig[20]; int dummy = float_digits(x, dig, &e10); (void)dummy;
        long double y = (long double)x / ld_pow10(e10);
        while (y >= 10.0L) { y /= 10.0L; e10++; } while (y < 1.0L) { y *= 10.0L; e10--; }
        long double m = y * ld_pow10(prec) + 0.5L; mant = (u64)m;
        u64 lim = 1; for (int i = 0; i < prec + 1; i++) lim *= 10;
        if (mant >= lim) { mant = lim / 10; e10++; }
    }
    if (prec > 17) prec = 17;
    char d[24]; int dn = prec + 1;
    for (int i = dn - 1; i >= 0; i--) { u64 r; mant = udivmod64(mant, 10, &r); d[i] = (char)('0' + (int)r); }
    out[k++] = d[0];
    if (prec > 0) { out[k++] = '.'; for (int i = 1; i < dn; i++) out[k++] = d[i]; }
    out[k++] = upper ? 'E' : 'e';
    int ee = e10; if (ee < 0) { out[k++] = '-'; ee = -ee; } else out[k++] = '+';
    if (ee < 10) out[k++] = '0';
    k += fmt_i64(ee, out + k);
    out[k] = 0;
}

static void add_commas(char *s, char *out) {       /* insert thousands separators into the integer part */
    int k = 0, i = 0;
    if (s[0] == '-') out[k++] = s[i++];
    int ds = i; while (s[i] >= '0' && s[i] <= '9') i++;
    int nd = i - ds;
    for (int j = 0; j < nd; j++) { out[k++] = s[ds + j]; int rem = nd - 1 - j; if (rem > 0 && rem % 3 == 0) out[k++] = ','; }
    while (s[i]) out[k++] = s[i++];
    out[k] = 0;
}

static int has_dot(const char *s, int n) { for (int i = 0; i < n; i++) if (s[i] == '.') return 1; return 0; }

static val format_value(val v, const char *spec, int sl) {
    int p = 0; char fill = ' ', align = 0, sign = '-', type = 0; int width = 0, prec = -1, zero = 0, comma = 0, alt = 0;
    if (sl >= 2 && (spec[1] == '<' || spec[1] == '>' || spec[1] == '^' || spec[1] == '=')) { fill = spec[0]; align = spec[1]; p = 2; }
    else if (sl >= 1 && (spec[0] == '<' || spec[0] == '>' || spec[0] == '^' || spec[0] == '=')) { align = spec[0]; p = 1; }
    if (p < sl && (spec[p] == '+' || spec[p] == '-' || spec[p] == ' ')) sign = spec[p++];
    if (p < sl && spec[p] == '#') { alt = 1; p++; }
    if (p < sl && spec[p] == '0') { zero = 1; p++; }
    while (p < sl && spec[p] >= '0' && spec[p] <= '9') width = width * 10 + (spec[p++] - '0');
    if (p < sl && (spec[p] == ',' || spec[p] == '_')) { comma = 1; p++; }
    if (p < sl && spec[p] == '.') { p++; prec = 0; while (p < sl && spec[p] >= '0' && spec[p] <= '9') prec = prec * 10 + (spec[p++] - '0'); }
    if (p < sl) type = spec[p++];
    if (p < sl) return raise_(C_ValueError, "Invalid format specifier");

    char nb[400]; const char *body = nb; int bl = 0; int numeric = 0, neg = 0;
    nb[0] = 0;
    if (v.t == T_BOOL && type && type != 's') v = vint(v.i);
    if (type == 0 && v.t != T_STR && v.t != T_INT && v.t != T_FLOAT && v.t != T_BOOL) {
        val s = to_str_val(v, 0); if (IS_ERR(s)) return s;
        body = STR(s)->s; bl = STR(s)->len;
    } else if (v.t == T_STR || type == 's' || (v.t == T_BOOL && !type)) {
        if (type && type != 's') return raise3(C_ValueError, "Unknown format code '", (char[]){type, 0}, "' for object of type 'str'");
        val s = to_str_val(v, 0); if (IS_ERR(s)) return s;
        body = STR(s)->s; bl = STR(s)->len;
        if (prec >= 0 && prec < bl) bl = prec;
    } else if (is_num(v)) {
        numeric = 1;
        if (v.t == T_INT && (type == 0 || type == 'd' || type == 'n')) { bl = fmt_i64(v.i, nb); }
        else if (v.t == T_INT && (type == 'x' || type == 'X' || type == 'o' || type == 'b')) {
            u64 u = v.i < 0 ? (u64)0 - (u64)v.i : (u64)v.i; int base = type == 'o' ? 8 : type == 'b' ? 2 : 16; char t[72]; int tn = 0;
            if (!u) t[tn++] = '0';
            while (u) { u64 r; u = udivmod64(u, (u64)base, &r); t[tn++] = (char)(r < 10 ? '0' + r : (type == 'X' ? 'A' : 'a') + r - 10); }
            int k = 0; if (v.i < 0) nb[k++] = '-';
            if (alt) { nb[k++] = '0'; nb[k++] = type; }
            while (tn) nb[k++] = t[--tn];
            nb[k] = 0; bl = k;
        } else if (v.t == T_INT && type == 'c') { nb[0] = (char)v.i; nb[1] = 0; bl = 1; numeric = 0; }
        else if (type == 'f' || type == 'F' || type == 'e' || type == 'E' || type == 'g' || type == 'G' || type == '%' || (type == 0 && v.t == T_FLOAT) || (v.t == T_INT && 0)) {
            double x = to_d(v);
            if (type == '%') x *= 100;
            if (d_isnan(x)) { memcpy(nb, "nan", 4); bl = 3; }
            else if (d_isinf(x)) { const char *s = x < 0 ? "-inf" : "inf"; bl = slen(s); memcpy(nb, s, (size_t)bl + 1); }
            else if (type == 'e' || type == 'E') { fmt_exp(x, prec < 0 ? 6 : prec, type == 'E', nb); bl = slen(nb); }
            else if (type == 'f' || type == 'F' || type == '%') { bl = fmt_fixed(x, prec < 0 ? 6 : prec, nb); }
            else if (type == 'g' || type == 'G' || (type == 0 && v.t == T_FLOAT && prec >= 0)) {
                int P = prec < 0 ? 6 : (prec == 0 ? 1 : prec);
                if (x == 0) { memcpy(nb, "0", 2); bl = 1; }
                else {
                    int e10; char dg[20]; float_digits(x < 0 ? -x : x, dg, &e10);
                    if (e10 < -4 || e10 >= P) { fmt_exp(x, P - 1, type == 'G', nb); bl = slen(nb);
                        /* strip trailing zeros of the mantissa */
                        char *e = nb; while (*e && *e != 'e' && *e != 'E') e++;
                        char tail[16]; int tl = 0; for (char *q = e; *q; q++) tail[tl++] = *q; tail[tl] = 0;
                        int m = (int)(e - nb); if (has_dot(nb, m)) { while (m > 0 && nb[m - 1] == '0') m--; if (m > 0 && nb[m - 1] == '.') m--; }
                        memcpy(nb + m, tail, (size_t)tl + 1); bl = m + tl;
                    } else {
                        bl = fmt_fixed(x, P - 1 - e10 > 0 ? P - 1 - e10 : 0, nb);
                        int has = 0; for (int i = 0; i < bl; i++) if (nb[i] == '.') has = 1;
                        if (has) { while (bl > 0 && nb[bl - 1] == '0') bl--; if (bl > 0 && nb[bl - 1] == '.') bl--; nb[bl] = 0; }
                    }
                }
                if (type == 0) { int dot = 0; for (int i = 0; i < bl; i++) if (nb[i] == '.' || nb[i] == 'e' || nb[i] == 'n' || nb[i] == 'i') dot = 1; if (!dot) { nb[bl++] = '.'; nb[bl++] = '0'; nb[bl] = 0; } }
            } else {   /* float, no type: repr (precision ignored) */
                bl = fmt_double(x, nb);
            }
            if (type == '%') { nb[bl++] = '%'; nb[bl] = 0; }
        } else return raise3(C_ValueError, "Unknown format code '", (char[]){type ? type : '?', 0}, v.t == T_FLOAT ? "' for object of type 'float'" : "' for object of type 'int'");
        if (numeric) {
            if (nb[0] == '-') neg = 1;
            if (comma) { char t2[480]; add_commas(nb, t2); int n2 = slen(t2); memcpy(nb, t2, (size_t)n2 + 1); bl = n2; }
            body = nb;
        }
    } else return raise_(C_TypeError, "unsupported format string passed to object.__format__");

    /* sign handling and padding */
    char sg[2] = {0, 0}; int sgl = 0;
    if (numeric) {
        if (neg) { sg[0] = '-'; sgl = 1; body++; bl--; }
        else if (sign == '+') { sg[0] = '+'; sgl = 1; }
        else if (sign == ' ') { sg[0] = ' '; sgl = 1; }
    }
    int total = sgl + bl;
    sb_t sb = {0, 0, 0};
    if (zero && !align && numeric) { align = '='; fill = '0'; }
    if (!align) align = numeric ? '>' : '<';
    int pad = width > total ? width - total : 0;
    int lp = 0, rp = 0, mp = 0;
    if (align == '<') rp = pad; else if (align == '>') lp = pad; else if (align == '^') { lp = pad / 2; rp = pad - lp; } else mp = pad;
    for (int i = 0; i < lp; i++) sb_add(&sb, &fill, 1);
    if (sgl) sb_add(&sb, sg, 1);
    for (int i = 0; i < mp; i++) sb_add(&sb, &fill, 1);
    sb_add(&sb, body, bl);
    for (int i = 0; i < rp; i++) sb_add(&sb, &fill, 1);
    return vstr_sb(&sb);
}

enum { X_OK = 0, X_BREAK, X_CONT, X_RET, X_ERR };
static val eval(node *n, env *e);
static int exec_block(node *s, env *e);

/* ================================================================ operators */
static str *S_ops[32], *S_rops[32];
static const char *const op_dunder[] = { 0, "__add__", "__sub__", "__mul__", "__truediv__", "__floordiv__", "__mod__", "__pow__",
    "__lshift__", "__rshift__", "__and__", "__or__", "__xor__" };
static const char *const op_rdunder[] = { 0, "__radd__", "__rsub__", "__rmul__", "__rtruediv__", "__rfloordiv__", "__rmod__", "__rpow__",
    "__rlshift__", "__rrshift__", "__rand__", "__ror__", "__rxor__" };
static const char *op_name_str(int op) {
    switch (op) { case OP_ADD: return "+"; case OP_SUB: return "-"; case OP_MUL: return "*"; case OP_DIV: return "/"; case OP_FDIV: return "//";
    case OP_MOD: return "%"; case OP_POW: return "** or pow()"; case OP_LSH: return "<<"; case OP_RSH: return ">>"; case OP_AND: return "&";
    case OP_OR: return "|"; case OP_XOR: return "^"; }
    return "?";
}
static val raise_binop(int op, val a, val b) {
    sb_t sb = {0, 0, 0};
    if (op == OP_ADD && a.t == T_STR) { sb_lit(&sb, "can only concatenate str (not \""); sb_cs(&sb, type_name(b)); sb_lit(&sb, "\") to str"); return raise_(C_TypeError, sb.p); }
    if (op == OP_ADD && a.t == T_LIST) { sb_lit(&sb, "can only concatenate list (not \""); sb_cs(&sb, type_name(b)); sb_lit(&sb, "\") to list"); return raise_(C_TypeError, sb.p); }
    sb_lit(&sb, "unsupported operand type(s) for "); sb_add(&sb, op_name_str(op), slen(op_name_str(op)));
    sb_lit(&sb, ": '"); sb_add(&sb, type_name(a), slen(type_name(a))); sb_lit(&sb, "' and '");
    sb_add(&sb, type_name(b), slen(type_name(b))); sb_lit(&sb, "'");
    return raise_(C_TypeError, sb.p);
}
static const char *OVF_MSG = "integer overflow (MerdenPy integers are 64-bit)";

static val str_percent(val fmt, val args);
static val set_binop(int op, val a, val b);

static val ipow(i64 base, i64 ex) {
    i64 r = 1;
    while (ex > 0) {
        if (ex & 1) { if (mul_ovf(r, base, &r)) return raise_(C_OverflowError, OVF_MSG); }
        ex >>= 1;
        if (ex && mul_ovf(base, base, &base)) return raise_(C_OverflowError, OVF_MSG);
    }
    return vint(r);
}

static val binop(int op, val a, val b) {
    if (is_num(a) && is_num(b)) {
        int af = a.t == T_FLOAT || b.t == T_FLOAT;
        i64 r;
        switch (op) {
        case OP_ADD: if (!af) { if (add_ovf(a.i, b.i, &r)) return raise_(C_OverflowError, OVF_MSG); return vint(r); } return vflt(to_d(a) + to_d(b));
        case OP_SUB: if (!af) { if (sub_ovf(a.i, b.i, &r)) return raise_(C_OverflowError, OVF_MSG); return vint(r); } return vflt(to_d(a) - to_d(b));
        case OP_MUL: if (!af) { if (mul_ovf(a.i, b.i, &r)) return raise_(C_OverflowError, OVF_MSG); return vint(r); } return vflt(to_d(a) * to_d(b));
        case OP_DIV: { double y = to_d(b); if (y == 0) return raise_(C_ZeroDivisionError, "division by zero"); return vflt(to_d(a) / y); }
        case OP_FDIV:
            if (!af) { if (b.i == 0) return raise_(C_ZeroDivisionError, "integer division or modulo by zero"); i64 q; idivmod(a.i, b.i, &q, 0); return vint(q); }
            { double y = to_d(b); if (y == 0) return raise_(C_ZeroDivisionError, "float floor division by zero"); return vflt(d_floor(to_d(a) / y)); }
        case OP_MOD:
            if (!af) { if (b.i == 0) return raise_(C_ZeroDivisionError, "integer division or modulo by zero"); i64 m; idivmod(a.i, b.i, 0, &m); return vint(m); }
            { double y = to_d(b); if (y == 0) return raise_(C_ZeroDivisionError, "float modulo by zero");
              double m = x_fmod(to_d(a), y); if (m != 0 && ((m < 0) != (y < 0))) m += y; return vflt(m); }
        case OP_POW:
            if (!af) { if (b.i >= 0) return ipow(a.i, b.i); if (a.i == 0) return raise_(C_ZeroDivisionError, "0.0 cannot be raised to a negative power"); return vflt(x_pow((double)a.i, (double)b.i)); }
            { double x = to_d(a), y = to_d(b); if (x == 0 && y < 0) return raise_(C_ZeroDivisionError, "0.0 cannot be raised to a negative power"); return vflt(x_pow(x, y)); }
        case OP_LSH: case OP_RSH: case OP_AND: case OP_OR: case OP_XOR:
            if (af) return raise_binop(op, a, b);
            if (op == OP_LSH) {
                if (b.i < 0) return raise_(C_ValueError, "negative shift count");
                if (a.i == 0) return vint(0);
                if (b.i >= 63) return raise_(C_OverflowError, OVF_MSG);
                i64 x = (i64)((u64)a.i << b.i); if ((x >> b.i) != a.i) return raise_(C_OverflowError, OVF_MSG);
                return vint(x);
            }
            if (op == OP_RSH) { if (b.i < 0) return raise_(C_ValueError, "negative shift count"); return vint(b.i >= 63 ? (a.i < 0 ? -1 : 0) : (a.i >> b.i)); }
            r = op == OP_AND ? (a.i & b.i) : op == OP_OR ? (a.i | b.i) : (a.i ^ b.i);
            if (a.t == T_BOOL && b.t == T_BOOL) return vbool((int)r);
            return vint(r);
        }
    }
    if (op == OP_ADD) {
        if (a.t == T_STR && b.t == T_STR) {
            str *x = STR(a), *y = STR(b);
            if (!y->len) return a;
            if (!x->len) return b;
            int L = x->len + y->len;
            if (L < 48) {
                str *r = (str *)amalloc(sizeof(str) + (size_t)L + 1);
                r->s = (char *)(r + 1); r->len = L;
                memcpy(r->s, x->s, (size_t)x->len); memcpy(r->s + x->len, y->s, (size_t)y->len); r->s[L] = 0;
                return vp(T_STR, r);
            }
            /* long strings share a growable buffer: "s += piece" in a loop costs amortised O(piece) memory */
            str *r = (str *)amalloc(sizeof(str));
            sbuf *bf = x->buf;
            if (bf && x->s == bf->d && bf->used == x->len && bf->cap >= L) {
                memcpy(bf->d + x->len, y->s, (size_t)y->len); bf->used = L;
            } else {
                int cap = L * 2;
                bf = (sbuf *)amalloc(sizeof(sbuf) + (size_t)cap + 1);
                memcpy(bf->d, x->s, (size_t)x->len); memcpy(bf->d + x->len, y->s, (size_t)y->len);
                bf->used = L; bf->cap = cap;
            }
            r->buf = bf; r->s = bf->d; r->len = L;
            return vp(T_STR, r);
        }
        if ((a.t == T_LIST && b.t == T_LIST) || (a.t == T_TUPLE && b.t == T_TUPLE)) {
            list *x = LST(a), *y = LST(b), *r = lnew(x->n + y->n);
            memcpy(r->a, x->a, sizeof(val) * (size_t)x->n); memcpy(r->a + x->n, y->a, sizeof(val) * (size_t)y->n); r->n = x->n + y->n;
            return a.t == T_LIST ? vlist(r) : vtuple(r);
        }
    }
    if (op == OP_MUL) {
        val s = a, c = b;
        if (is_int(a) && (b.t == T_STR || b.t == T_LIST || b.t == T_TUPLE)) { s = b; c = a; }
        if (is_int(c) && (s.t == T_STR || s.t == T_LIST || s.t == T_TUPLE)) {
            i64 cnt = c.i < 0 ? 0 : c.i;
            if (s.t == T_STR) {
                str *x = STR(s); if (cnt * x->len > 50 * 1024 * 1024) fatal(1);
                sb_t sb = {0, 0, 0}; for (i64 i = 0; i < cnt; i++) sb_add(&sb, x->s, x->len);
                return vstr_sb(&sb);
            }
            list *x = LST(s); if (cnt * x->n > 8 * 1024 * 1024) fatal(1);
            list *r = lnew((int)(cnt * x->n));
            for (i64 i = 0; i < cnt; i++) for (int j = 0; j < x->n; j++) lpush(r, x->a[j]);
            return s.t == T_LIST ? vlist(r) : vtuple(r);
        }
    }
    if (op == OP_MOD && a.t == T_STR) return str_percent(a, b);
    if ((a.t == T_SET || a.t == T_DICT) && (b.t == a.t) && (op == OP_OR || op == OP_AND || op == OP_SUB || op == OP_XOR)) return set_binop(op, a, b);
    if (a.t == T_INST) {
        val *m = cls_lookup(cls_of(a), S_ops[op]);
        if (m) { val args[2] = { a, b }; val r = call_val(*m, args, 2, 0, 0, 0); if (IS_ERR(r)) return r; if (!(r.t == T_NONE && 0)) return r; }
    }
    if (b.t == T_INST) {
        val *m = cls_lookup(cls_of(b), S_rops[op]);
        if (m) { val args[2] = { b, a }; return call_val(*m, args, 2, 0, 0, 0); }
    }
    return raise_binop(op, a, b);
}

static val set_binop(int op, val a, val b) {
    dict *x = DCT(a), *y = DCT(b), *r = dnew();
    int isd = a.t == T_DICT;
    if (isd && op != OP_OR) return raise_binop(op, a, b);
    for (int i = 0; i < x->used; i++) {
        if (x->k[i].t == T_ERR) continue;
        val *o = dget(y, x->k[i]);
        int keep = op == OP_OR ? 1 : op == OP_AND ? (o != 0) : op == OP_SUB ? (o == 0) : (o == 0);
        if (keep) dset(r, x->k[i], isd ? x->v[i] : NONE_V);
    }
    if (op == OP_OR || op == OP_XOR)
        for (int i = 0; i < y->used; i++) {
            if (y->k[i].t == T_ERR) continue;
            if (op == OP_OR || !dget(x, y->k[i])) dset(r, y->k[i], isd ? y->v[i] : NONE_V);
        }
    return vp(a.t, r);
}

static val unaryop(int op, val a) {
    if (op == OP_NEG) {
        if (a.t == T_FLOAT) return vflt(-a.d);
        if (is_int(a)) { if (a.i == (i64)((u64)1 << 63)) return raise_(C_OverflowError, OVF_MSG); return vint(-a.i); }
    } else if (op == OP_POS) { if (a.t == T_BOOL) return vint(a.i); if (is_num(a)) return a; }
    else if (op == OP_INV) { if (is_int(a)) return vint(~a.i); }
    if (a.t == T_INST) {
        val *m = cls_lookup(cls_of(a), snew(op == OP_NEG ? "__neg__" : op == OP_POS ? "__pos__" : "__invert__", op == OP_NEG ? 7 : op == OP_POS ? 7 : 10));
        if (m) { val args[1] = { a }; return call_val(*m, args, 1, 0, 0, 0); }
    }
    return raise3(C_TypeError, "bad operand type for unary operator: '", type_name(a), "'");
}

static val contains(val c, val x, int *res) {
    *res = 0;
    switch (c.t) {
    case T_LIST: case T_TUPLE: { list *l = LST(c); for (int i = 0; i < l->n; i++) if (veq(l->a[i], x)) { *res = 1; break; } return NONE_V; }
    case T_STR:
        if (x.t != T_STR) return raise3(C_TypeError, "'in <string>' requires string as left operand, not ", type_name(x), "");
        { str *h = STR(c), *nd = STR(x);
          for (int i = 0; i + nd->len <= h->len; i++) if (memcmp(h->s + i, nd->s, (size_t)nd->len) == 0) { *res = 1; break; }
          return NONE_V; }
    case T_DICT: case T_SET: { u32 hh; if (!vhash(x, &hh)) return raise3(C_TypeError, "unhashable type: '", type_name(x), "'"); *res = dget(DCT(c), x) != 0; return NONE_V; }
    case T_RANGE: {
        range_t *r = (range_t *)c.p;
        if (!is_int(x)) return NONE_V;
        if (r->c > 0 ? (x.i < r->a || x.i >= r->b) : (x.i > r->a || x.i <= r->b)) return NONE_V;
        i64 m; idivmod(x.i - r->a, r->c, 0, &m); *res = m == 0; return NONE_V;
    }
    case T_INST: {
        val *m = cls_lookup(cls_of(c), S_contains);
        if (m) { val args[2] = { c, x }; val r = call_val(*m, args, 2, 0, 0, 0); if (IS_ERR(r)) return r; *res = truthy(r); return NONE_V; }
        iter_t it; val e = iter_init(&it, c); if (IS_ERR(e)) return e;
        val v; int r;
        while ((r = iter_next(&it, &v)) > 0) if (veq(v, x)) { *res = 1; return NONE_V; }
        return r < 0 ? ERRV : NONE_V;
    }
    }
    return raise3(C_TypeError, "argument of type '", type_name(c), "' is not iterable");
}

static val compare_op(int op, val a, val b) {
    int r, res;
    switch (op) {
    case CMP_EQ: case CMP_NE: {
        if (a.t == T_INST) {
            val *m = cls_lookup(cls_of(a), S_eq);
            if (m) { val args[2] = { a, b }; val v = call_val(*m, args, 2, 0, 0, 0); if (IS_ERR(v)) return v; int t = truthy(v); return vbool(op == CMP_EQ ? t : !t); }
        }
        int eq = veq(a, b);
        return vbool(op == CMP_EQ ? eq : !eq);
    }
    case CMP_IS: case CMP_ISNOT: {
        int same;
        if (a.t != b.t) same = 0;
        else if (a.t == T_NONE) same = 1;
        else if (a.t == T_BOOL || a.t == T_INT) same = a.i == b.i;
        else if (a.t == T_STR || a.t == T_FLOAT) same = veq(a, b);
        else same = a.p == b.p;
        return vbool(op == CMP_IS ? same : !same);
    }
    case CMP_IN: case CMP_NOTIN: {
        val e = contains(b, a, &res); if (IS_ERR(e)) return e;
        return vbool(op == CMP_IN ? res : !res);
    }
    }
    if (a.t == T_SET && b.t == T_SET) {          /* subset / superset */
        dict *x = DCT(a), *y = DCT(b); int sub = 1, sup = 1;
        for (int i = 0; i < x->used; i++) if (x->k[i].t != T_ERR && !dget(y, x->k[i])) sub = 0;
        for (int i = 0; i < y->used; i++) if (y->k[i].t != T_ERR && !dget(x, y->k[i])) sup = 0;
        int eqs = sub && sup;
        return vbool(op == CMP_LE ? sub : op == CMP_GE ? sup : op == CMP_LT ? (sub && !eqs) : (sup && !eqs));
    }
    if (vcmp(a, b, &r)) {
        if (r == 2) return vbool(0);
        return vbool(op == CMP_LT ? r < 0 : op == CMP_LE ? r <= 0 : op == CMP_GT ? r > 0 : r >= 0);
    }
    if (a.t == T_INST || b.t == T_INST) {
        static const char *const nm[] = { "__lt__", "__le__", "__gt__", "__ge__" }, *const rn[] = { "__gt__", "__ge__", "__lt__", "__le__" };
        int k = op - CMP_LT;
        if (a.t == T_INST) { val *m = cls_lookup(cls_of(a), snew(nm[k], 6)); if (m) { val args[2] = { a, b }; return call_val(*m, args, 2, 0, 0, 0); } }
        if (b.t == T_INST) { val *m = cls_lookup(cls_of(b), snew(rn[k], 6)); if (m) { val args[2] = { b, a }; return call_val(*m, args, 2, 0, 0, 0); } }
    }
    {
        const char *s = op == CMP_LT ? "<" : op == CMP_LE ? "<=" : op == CMP_GT ? ">" : ">=";
        sb_t sb = {0, 0, 0}; sb_lit(&sb, "'"); sb_add(&sb, s, slen(s)); sb_lit(&sb, "' not supported between instances of '");
        sb_add(&sb, type_name(a), slen(type_name(a))); sb_lit(&sb, "' and '"); sb_add(&sb, type_name(b), slen(type_name(b))); sb_lit(&sb, "'");
        return raise_(C_TypeError, sb.p);
    }
}

/* ================================================================ attributes / items */
static int  method_id(str *name);
static val  call_bmeth(val self, int id, val *args, int n, str **kn, val *kv, int nk);
typedef struct { val self; cls *start; } superobj;

static val bind_attr(val owner, val *f) {        /* function found in a class -> bound method */
    if (f->t == T_FUNC || (f->t == T_BUILTIN && f->i == ID_EXC_INIT)) { umeth *m = (umeth *)amalloc(sizeof(umeth)); m->self = owner; m->fn = *f; return vp(T_UMETH, m); }
    return *f;
}

static val getattr_val(val o, str *name) {
    switch (o.t) {
    case T_INST: {
        inst *x = (inst *)o.p;
        val *r = dgets(x->attrs, name);
        if (r) return *r;
        r = cls_lookup(x->c, name);
        if (r) return bind_attr(o, r);
        if (seq(name->s, "__class__")) return vp(T_CLASS, x->c);
        if (seq(name->s, "__dict__")) return vp(T_DICT, x->attrs);
        break;
    }
    case T_CLASS: {
        cls *c = (cls *)o.p;
        val *r = cls_lookup(c, name);
        if (r) return *r;
        if (seq(name->s, "__name__")) return vp(T_STR, c->name);
        if (seq(name->s, "__dict__")) return vp(T_DICT, c->attrs);
        break;
    }
    case T_MODULE: { val *r = dgets((dict *)o.p, name); if (r) return *r; break; }
    case T_SUPER: {
        superobj *s = (superobj *)o.p;
        for (cls *c = s->start; c; c = c->base) { val *r = dgets(c->attrs, name); if (r) return bind_attr(s->self, r); }
        break;
    }
    case T_FUNC: if (seq(name->s, "__name__")) { func *f = (func *)o.p; return f->name ? vp(T_STR, f->name) : vcs("<lambda>"); } break;
    case T_BUILTIN: if (seq(name->s, "__name__")) return vcs(type_name(o)); break;
    default: {
        if (o.t == T_FLOAT || o.t == T_INT || o.t == T_BOOL) {
            if (seq(name->s, "real")) return o;
            if (seq(name->s, "imag")) return vint(0);
        }
        int id = method_id(name);
        if (id >= 0) { bmeth *b = (bmeth *)amalloc(sizeof(bmeth)); b->self = o; b->id = id; return vp(T_BMETH, b); }
    }
    }
    sb_t sb = {0, 0, 0};
    if (o.t == T_MODULE) { sb_lit(&sb, "module has no attribute '"); }
    else { sb_lit(&sb, "'"); sb_add(&sb, type_name(o), slen(type_name(o))); sb_lit(&sb, "' object has no attribute '"); }
    sb_add(&sb, name->s, name->len); sb_lit(&sb, "'");
    return raise_(C_AttributeError, sb.p);
}

static val setattr_val(val o, str *name, val v) {
    if (o.t == T_INST) { dset_s(((inst *)o.p)->attrs, name, v); return NONE_V; }
    if (o.t == T_CLASS) { dset_s(((cls *)o.p)->attrs, name, v); return NONE_V; }
    if (o.t == T_MODULE) { dset_s((dict *)o.p, name, v); return NONE_V; }
    return raise3(C_AttributeError, "'", type_name(o), "' object attribute is read-only");
}

static val key_error(val k) {
    val s = to_str_val(k, 1); if (IS_ERR(s)) return s;
    g_exc = make_exc(C_KeyError, 0);
    list *t = LST(*dgets(((inst *)g_exc.p)->attrs, S_args)); lpush(t, k);
    g_err_line = cur_line;
    return ERRV;
}

static val getitem_val(val o, val k) {
    switch (o.t) {
    case T_LIST: case T_TUPLE: {
        if (!is_int(k)) return raise3(C_TypeError, o.t == T_LIST ? "list" : "tuple", " indices must be integers or slices, not ", type_name(k));
        int i = norm_index(k.i, LST(o)->n);
        if (i < 0) return raise_(C_IndexError, o.t == T_LIST ? "list index out of range" : "tuple index out of range");
        return LST(o)->a[i];
    }
    case T_STR: {
        if (!is_int(k)) return raise3(C_TypeError, "string indices must be integers, not '", type_name(k), "'");
        int i = norm_index(k.i, STR(o)->len);
        if (i < 0) return raise_(C_IndexError, "string index out of range");
        return vstr(&STR(o)->s[i], 1);
    }
    case T_DICT: {
        u32 h; if (!vhash(k, &h)) return raise3(C_TypeError, "unhashable type: '", type_name(k), "'");
        val *r = dget(DCT(o), k); if (!r) return key_error(k);
        return *r;
    }
    case T_RANGE: {
        range_t *r = (range_t *)o.p; val ln = range_len_val(r);
        if (!is_int(k)) return raise_(C_TypeError, "range indices must be integers");
        int i = norm_index(k.i, (int)ln.i); if (i < 0) return raise_(C_IndexError, "range object index out of range");
        return vint(r->a + (i64)i * r->c);
    }
    case T_INST: {
        val *m = cls_lookup(cls_of(o), S_getitem);
        if (m) { val args[2] = { o, k }; return call_val(*m, args, 2, 0, 0, 0); }
        break;
    }
    }
    return raise3(C_TypeError, "'", type_name(o), "' object is not subscriptable");
}

static val setitem_val(val o, val k, val v) {
    switch (o.t) {
    case T_LIST: {
        if (!is_int(k)) return raise3(C_TypeError, "list indices must be integers or slices, not ", type_name(k), "");
        int i = norm_index(k.i, LST(o)->n); if (i < 0) return raise_(C_IndexError, "list assignment index out of range");
        LST(o)->a[i] = v; return NONE_V;
    }
    case T_DICT: if (!dset(DCT(o), k, v)) return raise3(C_TypeError, "unhashable type: '", type_name(k), "'"); return NONE_V;
    case T_INST: {
        val *m = cls_lookup(cls_of(o), S_setitem);
        if (m) { val args[3] = { o, k, v }; val r = call_val(*m, args, 3, 0, 0, 0); return IS_ERR(r) ? r : NONE_V; }
        break;
    }
    }
    return raise3(C_TypeError, "'", type_name(o), "' object does not support item assignment");
}

static val delitem_val(val o, val k) {
    if (o.t == T_LIST) {
        if (!is_int(k)) return raise_(C_TypeError, "list indices must be integers or slices");
        list *l = LST(o); int i = norm_index(k.i, l->n); if (i < 0) return raise_(C_IndexError, "list assignment index out of range");
        memmove(&l->a[i], &l->a[i + 1], sizeof(val) * (size_t)(l->n - i - 1)); l->n--; return NONE_V;
    }
    if (o.t == T_DICT || o.t == T_SET) { if (!ddel(DCT(o), k)) return key_error(k); return NONE_V; }
    return raise3(C_TypeError, "'", type_name(o), "' object doesn't support item deletion");
}

/* ================================================================ calls */
static val kwlookup(str **kn, val *kv, int nk, const char *name) {
    for (int i = 0; i < nk; i++) if (seq(kn[i]->s, name)) return kv[i];
    return V(T_ERR);
}

static val call_user(val fv, val *args, int n, str **kn, val *kv, int nk) {
    func *f = (func *)fv.p;
    if (stack_low() || g_depth > 900) return raise_(C_RecursionError, "maximum recursion depth exceeded");
    env *e = env_new(f->clo, f->def, 0);
    node *params = f->def->a;
    int saved_line = cur_line;
    int ai = 0, pi = 0;
    node *star = 0, *dstar = 0;
    list *extra = 0; dict *kwd = 0;
    for (node *p = params; p; p = p->next, pi++) {
        if (p->n == 1) { star = p; continue; }
        if (p->n == 2) { dstar = p; continue; }
        if (star && !p->n) {   /* keyword-only parameter after *args */
            continue;
        }
        if (ai < n) { env_set_local(e, p->s, args[ai++]); }
    }
    if (ai < n) {
        if (!star) {
            int cnt = 0; for (node *p = params; p; p = p->next) if (!p->n) cnt++;
            char nb[24], gb[24]; fmt_i64(cnt, nb); fmt_i64(n, gb);
            sb_t sb = {0, 0, 0}; sb_add(&sb, f->name ? f->name->s : "<lambda>", f->name ? f->name->len : 8);
            sb_lit(&sb, "() takes "); sb_add(&sb, nb, slen(nb)); sb_cs(&sb, cnt == 1 ? " positional argument but " : " positional arguments but ");
            sb_add(&sb, gb, slen(gb)); sb_cs(&sb, n == 1 ? " was given" : " were given");
            env_release(e); return raise_(C_TypeError, sb.p);
        }
        extra = lnew(n - ai);
        while (ai < n) lpush(extra, args[ai++]);
    }
    if (star) env_set_local(e, star->s, vtuple(extra ? extra : lnew(1)));
    if (dstar) { kwd = dnew(); env_set_local(e, dstar->s, vp(T_DICT, kwd)); }
    for (int i = 0; i < nk; i++) {
        node *hit = 0;
        for (node *p = params; p; p = p->next) if (!p->n && name_eq(p->s, kn[i])) { hit = p; break; }
        if (hit) {
            if (env_local(e, hit->s)) { sb_t sb = {0, 0, 0}; sb_add(&sb, f->name ? f->name->s : "<lambda>", f->name ? f->name->len : 8); sb_lit(&sb, "() got multiple values for argument '"); sb_add(&sb, kn[i]->s, kn[i]->len); sb_lit(&sb, "'"); env_release(e); return raise_(C_TypeError, sb.p); }
            env_set_local(e, hit->s, kv[i]);
        } else if (kwd) dset(kwd, vp(T_STR, kn[i]), kv[i]);
        else {
            sb_t sb = {0, 0, 0}; sb_add(&sb, f->name ? f->name->s : "<lambda>", f->name ? f->name->len : 8);
            sb_lit(&sb, "() got an unexpected keyword argument '"); sb_add(&sb, kn[i]->s, kn[i]->len); sb_lit(&sb, "'");
            env_release(e); return raise_(C_TypeError, sb.p);
        }
    }
    {   /* defaults and missing arguments */
        int idx = 0; int missing = 0; str *first_missing = 0;
        for (node *p = params; p; p = p->next, idx++) {
            if (p->n) continue;
            if (env_local(e, p->s)) continue;
            if (f->defs[idx].t != T_ERR) env_set_local(e, p->s, f->defs[idx]);
            else { missing++; if (!first_missing) first_missing = p->s; }
        }
        if (missing) {
            sb_t sb = {0, 0, 0}; sb_add(&sb, f->name ? f->name->s : "<lambda>", f->name ? f->name->len : 8);
            sb_lit(&sb, "() missing "); char mb[16]; fmt_i64(missing, mb); sb_add(&sb, mb, slen(mb));
            sb_cs(&sb, missing == 1 ? " required positional argument: '" : " required positional arguments, first: '");
            sb_add(&sb, first_missing->s, first_missing->len); sb_lit(&sb, "'");
            env_release(e); return raise_(C_TypeError, sb.p);
        }
    }
    e->owner = f->owner;
    if (f->owner && n > 0) e->self = args[0]; else e->self = NONE_V;
    env *sv_cur = g_cur; g_cur = e;
    g_depth++;
    val result;
    if (f->def->k == N_LAMBDA) { cur_line = f->def->line; result = eval(f->def->b, e); }
    else {
        int r = exec_block(f->def->b, e);
        if (r == X_ERR) result = ERRV;
        else if (r == X_RET) result = g_ret;
        else result = NONE_V;
    }
    g_depth--;
    g_cur = sv_cur;
    if (IS_ERR(result)) {
        if (g_ntb < MAX_TB) { g_tb[g_ntb].line = g_unw_line; g_tb[g_ntb].fn = f->name; g_ntb++; }
        g_unw_line = saved_line;
    }
    cur_line = saved_line;
    env_release(e);
    return result;
}

static val call_builtin(int id, val *args, int n, str **kn, val *kv, int nk);

static val instantiate(cls *c, val *args, int n, str **kn, val *kv, int nk) {
    val o = make_inst(c);
    val *init = cls_lookup(c, S_init);
    if (init) {
        val tmp[n + 1]; tmp[0] = o; for (int i = 0; i < n; i++) tmp[i + 1] = args[i];
        val r = call_val(*init, tmp, n + 1, kn, kv, nk);
        if (IS_ERR(r)) return r;
    } else if (n || nk) return raise2(C_TypeError, c->name->s, "() takes no arguments");
    return o;
}

static val call_val(val f, val *args, int n, str **kn, val *kv, int nk) {
    switch (f.t) {
    case T_FUNC: return call_user(f, args, n, kn, kv, nk);
    case T_BUILTIN: return call_builtin((int)f.i, args, n, kn, kv, nk);
    case T_BMETH: { bmeth *b = (bmeth *)f.p; return call_bmeth(b->self, b->id, args, n, kn, kv, nk); }
    case T_UMETH: {
        umeth *m = (umeth *)f.p;
        val tmp[n + 1]; tmp[0] = m->self; for (int i = 0; i < n; i++) tmp[i + 1] = args[i];
        return call_val(m->fn, tmp, n + 1, kn, kv, nk);
    }
    case T_CLASS: return instantiate((cls *)f.p, args, n, kn, kv, nk);
    case T_INST: {
        val *m = cls_lookup(cls_of(f), S_call);
        if (m) { val tmp[n + 1]; tmp[0] = f; for (int i = 0; i < n; i++) tmp[i + 1] = args[i]; return call_val(*m, tmp, n + 1, kn, kv, nk); }
        break;
    }
    }
    return raise3(C_TypeError, "'", type_name(f), "' object is not callable");
}

/* ================================================================ assignment */
static val assign_to(node *t, val v, env *e);

static val unpack_to(node *t, val v, env *e) {
    list *tmp = 0; val lv = to_seq_val(v); if (IS_ERR(lv)) return lv; tmp = LST(lv);
    int cnt = 0, star_at = -1; for (node *x = t->a; x; x = x->next) { if (x->k == N_STAR) star_at = cnt; cnt++; }
    if (star_at >= 0) {
        int fixed = cnt - 1;
        if (tmp->n < fixed) { char a2[24], b2[24]; fmt_i64(fixed, a2); fmt_i64(tmp->n, b2); return raise3(C_ValueError, "not enough values to unpack (expected at least ", a2, ")"); }
        int i = 0, src = 0;
        for (node *x = t->a; x; x = x->next, i++) {
            if (x->k == N_STAR) {
                int take = tmp->n - fixed; list *rest = lnew(take);
                for (int k = 0; k < take; k++) lpush(rest, tmp->a[src++]);
                val r = assign_to(x->a, vlist(rest), e); if (IS_ERR(r)) return r;
            } else { val r = assign_to(x, tmp->a[src++], e); if (IS_ERR(r)) return r; }
        }
        return NONE_V;
    }
    if (tmp->n != cnt) {
        char a[24], b[24]; fmt_i64(cnt, a); fmt_i64(tmp->n, b);
        sb_t sb = {0, 0, 0};
        if (tmp->n > cnt) { sb_lit(&sb, "too many values to unpack (expected "); sb_add(&sb, a, slen(a)); sb_lit(&sb, ")"); }
        else { sb_lit(&sb, "not enough values to unpack (expected "); sb_add(&sb, a, slen(a)); sb_lit(&sb, ", got "); sb_add(&sb, b, slen(b)); sb_lit(&sb, ")"); }
        return raise_(C_ValueError, sb.p);
    }
    int i = 0;
    for (node *x = t->a; x; x = x->next, i++) { val r = assign_to(x, tmp->a[i], e); if (IS_ERR(r)) return r; }
    return NONE_V;
}

static val assign_to(node *t, val v, env *e) {
    switch (t->k) {
    case N_NAME: assign_name(e, t->s, v); return NONE_V;
    case N_ATTR: { val o = TRY(eval(t->a, e)); return setattr_val(o, t->s, v); }
    case N_INDEX: {
        val o = TRY(eval(t->a, e));
        if (t->b->k == N_SLICE) {
            if (o.t != T_LIST) return raise_(C_TypeError, "slice assignment is only supported for lists");
            val lo = t->b->a ? TRY(eval(t->b->a, e)) : NONE_V, hi = t->b->b ? TRY(eval(t->b->b, e)) : NONE_V;
            val items = TRY(to_list_val(v)); list *l = LST(o), *it = LST(items);
            i64 a = lo.t == T_NONE ? 0 : lo.i, b = hi.t == T_NONE ? l->n : hi.i;
            if (a < 0) a += l->n; if (b < 0) b += l->n; if (a < 0) a = 0; if (b > l->n) b = l->n; if (a > l->n) a = l->n; if (b < a) b = a;
            list *r = lnew(l->n - (int)(b - a) + it->n);
            for (int i = 0; i < a; i++) lpush(r, l->a[i]);
            for (int i = 0; i < it->n; i++) lpush(r, it->a[i]);
            for (int i = (int)b; i < l->n; i++) lpush(r, l->a[i]);
            l->a = r->a; l->n = r->n; l->cap = r->cap;
            return NONE_V;
        }
        val k = TRY(eval(t->b, e));
        return setitem_val(o, k, v);
    }
    case N_TUPLE: case N_LIST: return unpack_to(t, v, e);
    }
    return raise_(C_SyntaxError, "cannot assign to expression");
}

/* ================================================================ evaluator */
static val make_func(node *def, env *e, int is_lambda) {
    func *f = (func *)amalloc(sizeof(func));
    f->def = def; f->name = is_lambda ? 0 : def->s;
    env *clo = e; while (clo->is_class && clo->parent) clo = clo->parent;
    f->clo = clo; env_capture(clo);
    int np = 0; for (node *p = def->a; p; p = p->next) np++;
    f->np = np; f->defs = (val *)amalloc(sizeof(val) * (size_t)(np + 1));
    int i = 0;
    for (node *p = def->a; p; p = p->next, i++) {
        if (p->a) { val d = eval(p->a, e); if (IS_ERR(d)) return d; f->defs[i] = d; } else f->defs[i] = V(T_ERR);
    }
    return vp(T_FUNC, f);
}

static val eval_fstring(node *n, env *e) {
    sb_t sb = {0, 0, 0}; sb_t *sv = g_cap;
    for (node *p = n->a; p; p = p->next) {
        if (p->k == N_CONST) { sb_add(&sb, STR(p->v)->s, STR(p->v)->len); continue; }
        val v = eval(p->a, e); if (IS_ERR(v)) return v;
        val s;
        if (p->n == 'r') s = to_str_val(v, 1); else if (p->n == 's' || p->n == 'a') s = to_str_val(v, 0); else s = v;
        if (IS_ERR(s)) return s;
        val spec = NONE_V;
        if (p->b) { spec = eval(p->b, e); if (IS_ERR(spec)) return spec; }
        if (p->b && spec.t == T_STR && STR(spec)->len) {
            val f = format_value(s, STR(spec)->s, STR(spec)->len); if (IS_ERR(f)) return f;
            sb_add(&sb, STR(f)->s, STR(f)->len);
        } else {
            if (s.t != T_STR) { val t = to_str_val(s, 0); if (IS_ERR(t)) return t; s = t; }
            sb_add(&sb, STR(s)->s, STR(s)->len);
        }
    }
    g_cap = sv;
    return vstr_sb(&sb);
}

static val run_comp(node *n, env *e, node *clause, val acc);

static val comp_step(node *n, env *e, node *clause, val acc) {
    if (!clause) {
        if (n->k == N_DICTCOMP) { val k = TRY(eval(n->a, e)); val v = TRY(eval(n->d, e)); if (!dset(DCT(acc), k, v)) return raise3(C_TypeError, "unhashable type: '", type_name(k), "'"); }
        else {
            val x = TRY(eval(n->a, e));
            if (n->k == N_LISTCOMP) lpush(LST(acc), x);
            else if (!dset(DCT(acc), x, NONE_V)) return raise3(C_TypeError, "unhashable type: '", type_name(x), "'");
        }
        return NONE_V;
    }
    if (clause->k == N_COMPIF) {
        val c = TRY(eval(clause->a, e));
        if (!truthy(c)) return NONE_V;
        return comp_step(n, e, clause->next, acc);
    }
    val src = TRY(eval(clause->b, e));
    iter_t it; val err = iter_init(&it, src); if (IS_ERR(err)) return err;
    val x; int r;
    while ((r = iter_next(&it, &x)) > 0) {
        val a = assign_to(clause->a, x, e); if (IS_ERR(a)) return a;
        val s = comp_step(n, e, clause->next, acc); if (IS_ERR(s)) return s;
    }
    return r < 0 ? ERRV : NONE_V;
}

static val eval_comp(node *n, env *e) {
    env *ce = env_new(e, 0, 0);
    val acc = n->k == N_LISTCOMP ? vlist(lnew(8)) : n->k == N_SETCOMP ? vp(T_SET, dnew()) : vp(T_DICT, dnew());
    val r = comp_step(n, ce, n->b, acc);
    env_release(ce);
    if (IS_ERR(r)) return r;
    return acc;
}

static val eval_call(node *n, env *e);

static val eval(node *n, env *e) {
    switch (n->k) {
    case N_CONST: return n->v;
    case N_NAME: {
        val *r = lookup(e, n->s);
        if (r) return *r;
        cur_line = n->line;
        return raise3(C_NameError, "name '", n->s->s, "' is not defined");
    }
    case N_LIST: case N_TUPLE: {
        list *l = lnew(8);
        for (node *x = n->a; x; x = x->next) { val v = eval(x, e); if (IS_ERR(v)) return v; lpush(l, v); }
        return n->k == N_LIST ? vlist(l) : vtuple(l);
    }
    case N_SET: {
        dict *d = dnew();
        for (node *x = n->a; x; x = x->next) { val v = eval(x, e); if (IS_ERR(v)) return v; if (!dset(d, v, NONE_V)) return raise3(C_TypeError, "unhashable type: '", type_name(v), "'"); }
        return vp(T_SET, d);
    }
    case N_DICT: {
        dict *d = dnew();
        for (node *x = n->a; x; x = x->next->next) {
            val k = eval(x, e); if (IS_ERR(k)) return k;
            val v = eval(x->next, e); if (IS_ERR(v)) return v;
            if (!dset(d, k, v)) { cur_line = x->line; return raise3(C_TypeError, "unhashable type: '", type_name(k), "'"); }
        }
        return vp(T_DICT, d);
    }
    case N_BIN: {
        val a = eval(n->a, e); if (IS_ERR(a)) return a;
        val b = eval(n->b, e); if (IS_ERR(b)) return b;
        cur_line = n->line;
        return binop(n->n, a, b);
    }
    case N_UNARY: { val a = eval(n->a, e); if (IS_ERR(a)) return a; cur_line = n->line; return unaryop(n->n, a); }
    case N_AND: { val a = eval(n->a, e); if (IS_ERR(a)) return a; if (!truthy(a)) return a; return eval(n->b, e); }
    case N_OR: { val a = eval(n->a, e); if (IS_ERR(a)) return a; if (truthy(a)) return a; return eval(n->b, e); }
    case N_NOT: { val a = eval(n->a, e); if (IS_ERR(a)) return a; return vbool(!truthy(a)); }
    case N_CMP: {
        val left = eval(n->a, e); if (IS_ERR(left)) return left;
        for (node *c = n->b; c; c = c->next) {
            val right = eval(c->a, e); if (IS_ERR(right)) return right;
            cur_line = c->line;
            val r = compare_op(c->n, left, right); if (IS_ERR(r)) return r;
            if (!truthy(r) || !c->next) return r;
            left = right;
        }
        return vbool(1);
    }
    case N_TERN: { val c = eval(n->a, e); if (IS_ERR(c)) return c; return truthy(c) ? eval(n->b, e) : eval(n->c, e); }
    case N_CALL: return eval_call(n, e);
    case N_ATTR: { val o = eval(n->a, e); if (IS_ERR(o)) return o; cur_line = n->line; return getattr_val(o, n->s); }
    case N_INDEX: {
        val o = eval(n->a, e); if (IS_ERR(o)) return o;
        if (n->b->k == N_SLICE) {
            val lo = NONE_V, hi = NONE_V, st = NONE_V;
            if (n->b->a) { lo = eval(n->b->a, e); if (IS_ERR(lo)) return lo; }
            if (n->b->b) { hi = eval(n->b->b, e); if (IS_ERR(hi)) return hi; }
            if (n->b->c) { st = eval(n->b->c, e); if (IS_ERR(st)) return st; }
            cur_line = n->line;
            if (o.t == T_RANGE) { val l = to_list_val(o); if (IS_ERR(l)) return l; o = l; }
            if (o.t != T_STR && o.t != T_LIST && o.t != T_TUPLE) return raise3(C_TypeError, "'", type_name(o), "' object is not subscriptable");
            return slice_obj(o, lo, hi, st);
        }
        val k = eval(n->b, e); if (IS_ERR(k)) return k;
        cur_line = n->line;
        return getitem_val(o, k);
    }
    case N_LAMBDA: return make_func(n, e, 1);
    case N_LISTCOMP: case N_SETCOMP: case N_DICTCOMP: return eval_comp(n, e);
    case N_FSTR: cur_line = n->line; return eval_fstring(n, e);
    }
    return raise_(C_RuntimeError, "internal error: bad expression node");
}

static val eval_call(node *n, env *e) {
    node *fn = n->a;
    cur_line = n->line;
    val self = NONE_V; int has_self = 0;
    val f;
    int bm_id = -1; val bm_self = NONE_V;
    if (fn->k == N_NAME && fn->s->len == 5 && seq(fn->s->s, "super") && !n->b) {
        env *x = e; while (x && !x->owner) x = x->parent;
        if (!x || !x->owner) return raise_(C_RuntimeError, "super(): no arguments outside of a class method");
        superobj *s = (superobj *)amalloc(sizeof(superobj)); s->self = x->self; s->start = x->owner->base;
        return vp(T_SUPER, s);
    }
    if (fn->k == N_ATTR) {
        val o = eval(fn->a, e); if (IS_ERR(o)) return o;
        cur_line = n->line;
        if (o.t == T_INST) {
            inst *x = (inst *)o.p;
            val *r = dgets(x->attrs, fn->s);
            if (r) f = *r;
            else {
                r = cls_lookup(x->c, fn->s);
                if (r && r->t == T_FUNC) { f = *r; self = o; has_self = 1; }
                else if (r) f = *r;
                else { val g = getattr_val(o, fn->s); if (IS_ERR(g)) return g; f = g; }
            }
        } else if (o.t == T_STR || o.t == T_LIST || o.t == T_DICT || o.t == T_SET || o.t == T_TUPLE || o.t == T_INT || o.t == T_FLOAT || o.t == T_BOOL || o.t == T_RANGE) {
            if (fn->n == -1) fn->n = method_id(fn->s);
            if (fn->n >= 0) { bm_id = fn->n; bm_self = o; f = NONE_V; }
            else { val g = getattr_val(o, fn->s); if (IS_ERR(g)) return g; f = g; }
        } else { val g = getattr_val(o, fn->s); if (IS_ERR(g)) return g; f = g; }
    } else { f = eval(fn, e); if (IS_ERR(f)) return f; }

    /* gather arguments */
    int simple = 1, np = 0, nkw = 0;
    for (node *a = n->b; a; a = a->next) { if (a->k == N_STAR || a->k == N_DSTAR) simple = 0; else if (a->k == N_KWARG) nkw++; else np++; }
    if (simple && np <= 12 && nkw <= 6) {
        val argv[14]; str *kn[6]; val kv[6];
        int na = 0, nk = 0;
        if (has_self) argv[na++] = self;
        for (node *a = n->b; a; a = a->next) {
            val v = eval(a->k == N_KWARG ? a->a : a, e); if (IS_ERR(v)) return v;
            if (a->k == N_KWARG) { kn[nk] = a->s; kv[nk++] = v; } else argv[na++] = v;
        }
        cur_line = n->line;
        if (bm_id >= 0) return call_bmeth(bm_self, bm_id, argv, na, kn, kv, nk);
        return call_val(f, argv, na, kn, kv, nk);
    }
    list *pos = lnew(np + 4), *kns = lnew(4), *kvs = lnew(4);
    if (has_self) lpush(pos, self);
    for (node *a = n->b; a; a = a->next) {
        if (a->k == N_STAR) {
            val s = eval(a->a, e); if (IS_ERR(s)) return s;
            val l = to_seq_val(s); if (IS_ERR(l)) return l;
            for (int i = 0; i < LST(l)->n; i++) lpush(pos, LST(l)->a[i]);
        } else if (a->k == N_DSTAR) {
            val d = eval(a->a, e); if (IS_ERR(d)) return d;
            if (d.t != T_DICT) return raise_(C_TypeError, "argument after ** must be a mapping");
            for (int i = 0; i < DCT(d)->used; i++) {
                if (DCT(d)->k[i].t == T_ERR) continue;
                if (DCT(d)->k[i].t != T_STR) return raise_(C_TypeError, "keywords must be strings");
                lpush(kns, DCT(d)->k[i]); lpush(kvs, DCT(d)->v[i]);
            }
        } else if (a->k == N_KWARG) {
            val v = eval(a->a, e); if (IS_ERR(v)) return v;
            lpush(kns, vp(T_STR, a->s)); lpush(kvs, v);
        } else { val v = eval(a, e); if (IS_ERR(v)) return v; lpush(pos, v); }
    }
    int nk = kns->n; str **knp = (str **)amalloc(sizeof(str *) * (size_t)(nk + 1));
    for (int i = 0; i < nk; i++) knp[i] = STR(kns->a[i]);
    cur_line = n->line;
    if (bm_id >= 0) return call_bmeth(bm_self, bm_id, pos->a, pos->n, knp, kvs->a, nk);
    return call_val(f, pos->a, pos->n, knp, kvs->a, nk);
}

/* ================================================================ statements */
static val g_cur_exc;                 /* exception being handled (for bare 'raise') */
static int g_echo;                    /* REPL: print values of expression statements */

static int poll_break(void) {
    if (&mpy_break_flag && mpy_break_flag) { mpy_break_flag = 0; raise_(C_KeyboardInterrupt, ""); return 1; }
    maybe_refresh();
    return 0;
}

static int exec_stmt(node *s, env *e);

static int exec_block(node *s, env *e) {
    for (; s; s = s->next) { int r = exec_stmt(s, e); if (r) return r; }
    return X_OK;
}

static val import_module(str *name);

static int handler_matches(node *h, env *e, int *err) {
    if (!h->a) return 1;
    val t = eval(h->a, e);
    if (IS_ERR(t)) { *err = 1; return 0; }
    cls *ec = cls_of(g_exc);
    if (t.t == T_CLASS) return cls_sub(ec, (cls *)t.p);
    if (t.t == T_TUPLE) {
        for (int i = 0; i < LST(t)->n; i++) { val c = LST(t)->a[i]; if (c.t == T_CLASS && cls_sub(ec, (cls *)c.p)) return 1; }
        return 0;
    }
    raise_(C_TypeError, "catching classes that do not inherit from BaseException is not allowed"); *err = 1; return 0;
}

static int exec_stmt(node *s, env *e) {
    cur_line = s->line;
    if ((++g_steps & 0x1FFF) == 0 && poll_break()) return X_ERR;
    switch (s->k) {
    case N_EXPR: {
        val v = eval(s->a, e);
        if (IS_ERR(v)) return X_ERR;
        if (g_echo && e == g_glob && v.t != T_NONE) {
            if (write_val(v, 1)) return X_ERR;
            emits("\n");
        }
        return X_OK;
    }
    case N_ASSIGN: {
        val v = eval(s->b, e); if (IS_ERR(v)) return X_ERR;
        for (node *t = s->a; t; t = t->next) { cur_line = s->line; if (IS_ERR(assign_to(t, v, e))) return X_ERR; }
        return X_OK;
    }
    case N_AUG: {
        node *t = s->a; val cur, rhs;
        if (t->k == N_NAME) {
            val *p = lookup(e, t->s);
            if (!p) { raise3(C_NameError, "name '", t->s->s, "' is not defined"); return X_ERR; }
            cur = *p;
            rhs = eval(s->b, e); if (IS_ERR(rhs)) return X_ERR;
            if (s->n == OP_ADD && cur.t == T_LIST) {          /* in-place extend */
                val l = to_list_val(rhs); if (IS_ERR(l)) return X_ERR;
                for (int i = 0; i < LST(l)->n; i++) lpush(LST(cur), LST(l)->a[i]);
                return X_OK;
            }
            cur_line = s->line;
            val r = binop(s->n, cur, rhs); if (IS_ERR(r)) return X_ERR;
            assign_name(e, t->s, r); return X_OK;
        }
        if (t->k == N_ATTR) {
            val o = eval(t->a, e); if (IS_ERR(o)) return X_ERR;
            cur = getattr_val(o, t->s); if (IS_ERR(cur)) return X_ERR;
            rhs = eval(s->b, e); if (IS_ERR(rhs)) return X_ERR;
            val r = binop(s->n, cur, rhs); if (IS_ERR(r)) return X_ERR;
            return IS_ERR(setattr_val(o, t->s, r)) ? X_ERR : X_OK;
        }
        if (t->k == N_INDEX && t->b->k != N_SLICE) {
            val o = eval(t->a, e); if (IS_ERR(o)) return X_ERR;
            val k = eval(t->b, e); if (IS_ERR(k)) return X_ERR;
            cur = getitem_val(o, k); if (IS_ERR(cur)) return X_ERR;
            rhs = eval(s->b, e); if (IS_ERR(rhs)) return X_ERR;
            if (s->n == OP_ADD && cur.t == T_LIST) { val l = to_list_val(rhs); if (IS_ERR(l)) return X_ERR; for (int i = 0; i < LST(l)->n; i++) lpush(LST(cur), LST(l)->a[i]); return X_OK; }
            val r = binop(s->n, cur, rhs); if (IS_ERR(r)) return X_ERR;
            return IS_ERR(setitem_val(o, k, r)) ? X_ERR : X_OK;
        }
        raise_(C_SyntaxError, "illegal expression for augmented assignment"); return X_ERR;
    }
    case N_IF: {
        val v = eval(s->a, e); if (IS_ERR(v)) return X_ERR;
        if (truthy(v)) return exec_block(s->b, e);
        return s->c ? exec_block(s->c, e) : X_OK;
    }
    case N_WHILE: {
        for (;;) {
            cur_line = s->line;
            val v = eval(s->a, e); if (IS_ERR(v)) return X_ERR;
            if (!truthy(v)) break;
            int r = exec_block(s->b, e);
            if (r == X_BREAK) return X_OK;
            if (r == X_CONT || r == X_OK) { if ((++g_steps & 0x1FFF) == 0 && poll_break()) return X_ERR; continue; }
            return r;
        }
        return s->c ? exec_block(s->c, e) : X_OK;
    }
    case N_FOR: {
        val src = eval(s->b, e); if (IS_ERR(src)) return X_ERR;
        iter_t it; val er = iter_init(&it, src); if (IS_ERR(er)) return X_ERR;
        val x; int r, broke = 0;
        while ((r = iter_next(&it, &x)) > 0) {
            if (IS_ERR(assign_to(s->a, x, e))) return X_ERR;
            int br = exec_block(s->c, e);
            if (br == X_BREAK) { broke = 1; break; }
            if (br == X_CONT || br == X_OK) { if ((++g_steps & 0x1FFF) == 0 && poll_break()) return X_ERR; continue; }
            return br;
        }
        if (r < 0) return X_ERR;
        if (!broke && s->d) return exec_block(s->d, e);
        return X_OK;
    }
    case N_DEF: { val f = make_func(s, e, 0); if (IS_ERR(f)) return X_ERR; assign_name(e, s->s, f); return X_OK; }
    case N_CLASS: {
        cls *base = 0; cls *bases[8]; int nb = 0;
        for (node *b = s->a; b; b = b->next) {
            val bv = eval(b, e); if (IS_ERR(bv)) return X_ERR;
            if (bv.t != T_CLASS) { raise_(C_TypeError, "base must be a class"); return X_ERR; }
            if (nb < 8) bases[nb++] = (cls *)bv.p;
        }
        if (nb) base = bases[0];
        cls *c = cls_new(s->s->s, base ? base : C_object);
        env *ce = env_new(e, 0, 1); ce->is_class = 1;
        int r = exec_block(s->b, ce);
        if (r == X_ERR) return X_ERR;
        c->attrs = ce->vars;
        for (int i = 0; i < c->attrs->used; i++) {
            if (c->attrs->k[i].t == T_ERR) continue;
            if (c->attrs->v[i].t == T_FUNC) ((func *)c->attrs->v[i].p)->owner = c;
        }
        assign_name(e, s->s, vp(T_CLASS, c));
        return X_OK;
    }
    case N_RETURN: {
        if (s->a) { val v = eval(s->a, e); if (IS_ERR(v)) return X_ERR; g_ret = v; } else g_ret = NONE_V;
        return X_RET;
    }
    case N_PASS: case N_GLOBAL: case N_NONLOCAL: return X_OK;
    case N_BREAK: return X_BREAK;
    case N_CONTINUE: return X_CONT;
    case N_TRY: {
        int r = exec_block(s->a, e);
        if (r == X_ERR) {
            for (node *h = s->b; h; h = h->next) {
                int err = 0;
                cur_line = h->line;
                int m = handler_matches(h, e, &err);
                if (err) { r = X_ERR; break; }
                if (m) {
                    val sv_cur = g_cur_exc; val exc = g_exc; g_cur_exc = exc; g_ntb = 0;
                    if (h->s) assign_name(e, h->s, exc);
                    r = exec_block(h->b, e);
                    g_cur_exc = sv_cur;
                    if (h->s && r != X_ERR) { if (e->vars) ddel(e->vars, vp(T_STR, h->s)); }
                    break;
                }
            }
        } else if (r == X_OK && s->c) r = exec_block(s->c, e);
        if (s->d) {
            val sv_ret = g_ret, sv_exc = g_exc; int sv_line = g_err_line, sv_unw = g_unw_line, sv_ntb = g_ntb;
            int fr = exec_block(s->d, e);
            if (fr != X_OK) return fr;
            g_ret = sv_ret; g_exc = sv_exc; g_err_line = sv_line; g_unw_line = sv_unw; g_ntb = sv_ntb;
        }
        return r;
    }
    case N_RAISE: {
        if (!s->a) {
            if (g_cur_exc.t != T_INST) { raise_(C_RuntimeError, "No active exception to reraise"); return X_ERR; }
            g_exc = g_cur_exc; g_err_line = s->line; g_unw_line = s->line; g_ntb = 0; return X_ERR;
        }
        val x = eval(s->a, e); if (IS_ERR(x)) return X_ERR;
        if (x.t == T_CLASS) { x = call_val(x, 0, 0, 0, 0, 0); if (IS_ERR(x)) return X_ERR; }
        if (!is_exc_inst(x)) { raise_(C_TypeError, "exceptions must derive from BaseException"); return X_ERR; }
        g_exc = x; g_err_line = s->line; g_unw_line = s->line; g_ntb = 0;
        return X_ERR;
    }
    case N_ASSERT: {
        val c = eval(s->a, e); if (IS_ERR(c)) return X_ERR;
        if (truthy(c)) return X_OK;
        if (s->b) {
            val m = eval(s->b, e); if (IS_ERR(m)) return X_ERR;
            val ms = to_str_val(m, 0); if (IS_ERR(ms)) return X_ERR;
            ms = vstr(STR(ms)->s, STR(ms)->len);
            cur_line = s->line; raise_(C_AssertionError, STR(ms)->s);
        } else { cur_line = s->line; raise_(C_AssertionError, ""); }
        return X_ERR;
    }
    case N_DEL:
        for (node *t = s->a->k == N_TUPLE ? s->a->a : s->a; t; t = t->next) {
            if (t->k == N_NAME) {
                if (e->vars) { if (!ddel(e->vars, vp(T_STR, t->s))) { raise3(C_NameError, "name '", t->s->s, "' is not defined"); return X_ERR; } }
                else { int found = 0; for (int i = 0; i < e->n; i++) if (name_eq(e->names[i], t->s)) { e->names[i] = e->names[e->n - 1]; e->vals[i] = e->vals[e->n - 1]; e->n--; found = 1; break; } if (!found) { raise3(C_NameError, "name '", t->s->s, "' is not defined"); return X_ERR; } }
            } else if (t->k == N_INDEX && t->b->k != N_SLICE) {
                val o = eval(t->a, e); if (IS_ERR(o)) return X_ERR; val k = eval(t->b, e); if (IS_ERR(k)) return X_ERR;
                if (IS_ERR(delitem_val(o, k))) return X_ERR;
            } else if (t->k == N_ATTR) {
                val o = eval(t->a, e); if (IS_ERR(o)) return X_ERR;
                if (o.t == T_INST) ddel(((inst *)o.p)->attrs, vp(T_STR, t->s));
            } else { raise_(C_SyntaxError, "cannot delete expression"); return X_ERR; }
            if (s->a->k != N_TUPLE) break;
        }
        return X_OK;
    case N_IMPORT: {
        val m = import_module(s->s); if (IS_ERR(m)) return X_ERR;
        assign_name(e, s->v.t == T_STR ? STR(s->v) : s->s, m);
        return X_OK;
    }
    case N_FROM: {
        val m = import_module(s->s); if (IS_ERR(m)) return X_ERR;
        dict *md = (dict *)m.p;
        if (s->n == 1) { for (int i = 0; i < md->used; i++) if (md->k[i].t == T_STR) assign_name(e, STR(md->k[i]), md->v[i]); return X_OK; }
        for (node *x = s->a; x; x = x->next) {
            val *r = dgets(md, x->s);
            if (!r) { raise3(C_ImportError, "cannot import name '", x->s->s, "'"); return X_ERR; }
            assign_name(e, x->v.t == T_STR ? STR(x->v) : x->s, *r);
        }
        return X_OK;
    }
    }
    raise_(C_RuntimeError, "internal error: bad statement"); return X_ERR;
}

/* ================================================================ builtin functions */
#define BUILTINS(X) X(print) X(input) X(len) X(range) X(int) X(float) X(str) X(bool) X(list) X(tuple) X(dict) X(set) X(frozenset) \
    X(abs) X(min) X(max) X(sum) X(sorted) X(reversed) X(enumerate) X(zip) X(map) X(filter) X(isinstance) X(issubclass) X(hasattr) \
    X(getattr) X(setattr) X(callable) X(type) X(id) X(round) X(pow) X(divmod) X(chr) X(ord) X(hex) X(bin) X(oct) X(any) X(all) \
    X(repr) X(format) X(iter) X(next) X(exit) X(quit) X(hash) X(ascii) X(vars)
#define MODFUNCS(X) X(math, sqrt) X(math, sin) X(math, cos) X(math, tan) X(math, asin) X(math, acos) X(math, atan) X(math, atan2) \
    X(math, exp) X(math, log) X(math, log2) X(math, log10) X(math, floor) X(math, ceil) X(math, fabs) X(math, pow) X(math, fmod) \
    X(math, hypot) X(math, degrees) X(math, radians) X(math, isnan) X(math, isinf) X(math, gcd) X(math, trunc) X(math, factorial) \
    X(math, isqrt) X(math, isclose) \
    X(random, seed) X(random, random) X(random, randint) X(random, randrange) X(random, choice) X(random, shuffle) X(random, uniform) \
    X(time, time) X(time, sleep) X(time, perf_counter) X(sys, exit) X(sysout, write) X(sysout, flush)

enum {
    B__NONE = 0,
#define X(n) B_##n,
    BUILTINS(X)
#undef X
#define X(m, n) B_##m##_##n,
    MODFUNCS(X)
#undef X
    B__COUNT
};
static const char *const builtin_names[] = {
    "",
#define X(n) #n,
    BUILTINS(X)
#undef X
#define X(m, n) #n,
    MODFUNCS(X)
#undef X
    ""
};
static val vbi(int id) { val v = V(T_BUILTIN); v.i = id; return v; }
static const char *builtin_name(int id) { return id > 0 && id < B__COUNT ? builtin_names[id] : "?"; }

static val *kwget(str **kn, val *kv, int nk, const char *name) {
    for (int i = 0; i < nk; i++) if (seq(kn[i]->s, name)) return &kv[i];
    return 0;
}

static val argerr(const char *fn, const char *what) { return raise3(C_TypeError, fn, "() ", what); }
#define NEED(lo, hi) do { if (n < (lo) || n > (hi)) return argerr(builtin_name(id), (lo) == (hi) ? "takes a different number of arguments" : "wrong number of arguments"); } while (0)

/* ---- sorting ---- */
static val sort_lt(val a, val b, int *lt) {
    int r;
    if (vcmp(a, b, &r)) { *lt = r < 0; return NONE_V; }
    val c = compare_op(CMP_LT, a, b); if (IS_ERR(c)) return c;
    *lt = truthy(c); return NONE_V;
}
static val sort_values(val *keys, val *vals, int n, int reverse) {
    if (n < 2) return NONE_V;
    val *tk_ = (val *)amalloc(sizeof(val) * (size_t)n), *tv = (val *)amalloc(sizeof(val) * (size_t)n);
    for (int w = 1; w < n; w *= 2) {
        for (int lo = 0; lo < n; lo += 2 * w) {
            int mid = lo + w < n ? lo + w : n, hi = lo + 2 * w < n ? lo + 2 * w : n, i = lo, j = mid, k = lo;
            while (i < mid && j < hi) {
                int lt; val e;
                if (reverse) e = sort_lt(keys[i], keys[j], &lt); else e = sort_lt(keys[j], keys[i], &lt);
                if (IS_ERR(e)) return e;
                /* stable: take from the right only when strictly smaller (ascending) / strictly larger (descending) */
                if (lt) { tk_[k] = keys[j]; tv[k++] = vals[j++]; } else { tk_[k] = keys[i]; tv[k++] = vals[i++]; }
            }
            while (i < mid) { tk_[k] = keys[i]; tv[k++] = vals[i++]; }
            while (j < hi) { tk_[k] = keys[j]; tv[k++] = vals[j++]; }
        }
        memcpy(keys, tk_, sizeof(val) * (size_t)n); memcpy(vals, tv, sizeof(val) * (size_t)n);
    }
    return NONE_V;
}
static val sort_list(list *l, val keyf, int reverse) {
    int n = l->n;
    if (n < 2) return NONE_V;
    val *keys = (val *)amalloc(sizeof(val) * (size_t)n);
    if (keyf.t != T_NONE) for (int i = 0; i < n; i++) { val a[1] = { l->a[i] }; keys[i] = call_val(keyf, a, 1, 0, 0, 0); if (IS_ERR(keys[i])) return keys[i]; }
    else memcpy(keys, l->a, sizeof(val) * (size_t)n);
    return sort_values(keys, l->a, n, reverse);
}

/* ---- conversions ---- */
static val parse_int_str(str *s, int base) {
    int i = 0, n = s->len, neg = 0;
    while (i < n && (s->s[i] == ' ' || s->s[i] == '\t' || s->s[i] == '\n' || s->s[i] == '\r')) i++;
    while (n > i && (s->s[n - 1] == ' ' || s->s[n - 1] == '\t' || s->s[n - 1] == '\n' || s->s[n - 1] == '\r')) n--;
    if (i < n && (s->s[i] == '-' || s->s[i] == '+')) { neg = s->s[i] == '-'; i++; }
    if (base == 16 && i + 1 < n && s->s[i] == '0' && (s->s[i + 1] | 32) == 'x') i += 2;
    if (base == 2 && i + 1 < n && s->s[i] == '0' && (s->s[i + 1] | 32) == 'b') i += 2;
    if (base == 8 && i + 1 < n && s->s[i] == '0' && (s->s[i + 1] | 32) == 'o') i += 2;
    i64 v = 0; int any = 0;
    for (; i < n; i++) {
        char c = s->s[i];
        if (c == '_' && any) continue;
        int d = hexval(c); if (d < 0 || d >= base) { any = 0; break; }
        if (mul_ovf(v, base, &v) || add_ovf(v, d, &v)) return raise_(C_OverflowError, OVF_MSG);
        any = 1;
    }
    if (!any) {
        sb_t sb = {0, 0, 0}; char b[8]; fmt_i64(base, b);
        sb_lit(&sb, "invalid literal for int() with base "); sb_add(&sb, b, slen(b)); sb_lit(&sb, ": ");
        sb_t *sv = g_cap; g_cap = &sb; write_repr_str(s); g_cap = sv;
        return raise_(C_ValueError, sb.p);
    }
    return vint(neg ? -v : v);
}
static val parse_float_str(str *s) {
    int i = 0, n = s->len, neg = 0;
    while (i < n && (s->s[i] == ' ' || s->s[i] == '\t' || s->s[i] == '\n')) i++;
    while (n > i && (s->s[n - 1] == ' ' || s->s[n - 1] == '\t' || s->s[n - 1] == '\n')) n--;
    if (i < n && (s->s[i] == '-' || s->s[i] == '+')) { neg = s->s[i] == '-'; i++; }
    int len = n - i;
    if (len == 3 && (s->s[i] | 32) == 'i' && (s->s[i + 1] | 32) == 'n' && (s->s[i + 2] | 32) == 'f') return vflt(neg ? -1.0 / 0.0 : 1.0 / 0.0);
    if (len == 8 && (s->s[i] | 32) == 'i') return vflt(neg ? -1.0 / 0.0 : 1.0 / 0.0);
    if (len == 3 && (s->s[i] | 32) == 'n' && (s->s[i + 1] | 32) == 'a' && (s->s[i + 2] | 32) == 'n') return vflt(0.0 / 0.0);
    int digits = 0, j = i;
    while (j < n && s->s[j] >= '0' && s->s[j] <= '9') { j++; digits++; }
    if (j < n && s->s[j] == '.') { j++; while (j < n && s->s[j] >= '0' && s->s[j] <= '9') { j++; digits++; } }
    if (digits && j < n && (s->s[j] | 32) == 'e') { j++; if (j < n && (s->s[j] == '+' || s->s[j] == '-')) j++; int ed = 0; while (j < n && s->s[j] >= '0' && s->s[j] <= '9') { j++; ed++; } if (!ed) digits = 0; }
    if (!digits || j != n) {
        sb_t sb = {0, 0, 0}; sb_lit(&sb, "could not convert string to float: ");
        sb_t *sv = g_cap; g_cap = &sb; write_repr_str(s); g_cap = sv;
        return raise_(C_ValueError, sb.p);
    }
    double d = parse_float(s->s + i, n - i);
    return vflt(neg ? -d : d);
}

static val to_int_val(val v, val *basev) {
    int base = 10;
    if (basev) { if (!is_int(*basev)) return raise_(C_TypeError, "int() base must be an integer"); base = (int)basev->i; if (base < 2 || base > 36) return raise_(C_ValueError, "int() base must be >= 2 and <= 36"); }
    switch (v.t) {
    case T_INT: return v;
    case T_BOOL: return vint(v.i);
    case T_FLOAT:
        if (d_isnan(v.d)) return raise_(C_ValueError, "cannot convert float NaN to integer");
        if (d_isinf(v.d)) return raise_(C_OverflowError, "cannot convert float infinity to integer");
        if (v.d >= 9.2e18 || v.d <= -9.2e18) return raise_(C_OverflowError, OVF_MSG);
        return vint((i64)v.d);
    case T_STR: return parse_int_str(STR(v), base);
    case T_INST: { val *m = cls_lookup(cls_of(v), snew("__int__", 7)); if (m) { val a[1] = { v }; return call_val(*m, a, 1, 0, 0, 0); } break; }
    }
    return raise3(C_TypeError, "int() argument must be a string or a number, not '", type_name(v), "'");
}

static val builtin_round(val x, val *nd) {
    if (nd && nd->t != T_NONE) {
        if (!is_int(*nd)) return raise_(C_TypeError, "'" "float' object cannot be interpreted as an integer");
        int k = (int)nd->i;
        if (is_int(x)) {
            if (k >= 0) return vint(x.i);
            i64 q = 1; for (int i = 0; i < -k && i < 18; i++) q *= 10;
            i64 m; idivmod(x.i, q, 0, &m);
            i64 base = x.i - m, half2 = m * 2, bq;
            idivmod(base, q, &bq, 0);
            if (half2 > q || (half2 == q && (bq & 1))) base += q;
            return vint(base);
        }
        double d = to_d(x);
        if (d_isnan(d) || d_isinf(d)) return x;
        if (k > 15) return x;
        long double sc = ld_pow10(k < 0 ? -k : k), y = k >= 0 ? (long double)d * sc : (long double)d / sc;
        long double f = (long double)d_floor((double)y), diff = y - f, r;
        if (diff > 0.5L) r = f + 1; else if (diff < 0.5L) r = f; else r = ((i64)f % 2 == 0) ? f : f + 1;
        r = k >= 0 ? r / sc : r * sc;
        return vflt((double)r);
    }
    if (is_int(x)) return vint(x.i);
    if (x.t == T_FLOAT) {
        double d = x.d;
        if (d_isnan(d)) return raise_(C_ValueError, "cannot convert float NaN to integer");
        if (d_isinf(d)) return raise_(C_OverflowError, "cannot convert float infinity to integer");
        double f = d_floor(d), diff = d - f, r;
        if (diff > 0.5) r = f + 1; else if (diff < 0.5) r = f; else r = (x_fmod(f, 2.0) == 0) ? f : f + 1;
        if (r >= 9.2e18 || r <= -9.2e18) return raise_(C_OverflowError, OVF_MSG);
        return vint((i64)r);
    }
    return raise3(C_TypeError, "type ", type_name(x), " doesn't define __round__ method");
}

static int is_type_match(val v, val t) {
    if (t.t == T_BUILTIN) {
        switch ((int)t.i) {
        case B_int: return v.t == T_INT || v.t == T_BOOL;
        case B_float: return v.t == T_FLOAT;
        case B_str: return v.t == T_STR;
        case B_bool: return v.t == T_BOOL;
        case B_list: return v.t == T_LIST;
        case B_tuple: return v.t == T_TUPLE;
        case B_dict: return v.t == T_DICT;
        case B_set: case B_frozenset: return v.t == T_SET;
        }
        return 0;
    }
    if (t.t == T_CLASS) { if ((cls *)t.p == C_object) return 1; return v.t == T_INST && cls_sub(cls_of(v), (cls *)t.p); }
    return 0;
}

static val minmax(int id, val *a, int n, str **kn, val *kv, int nk) {
    int ismax = id == B_max;
    val *key = kwget(kn, kv, nk, "key"), *dflt = kwget(kn, kv, nk, "default");
    val items;
    if (n == 1) { items = to_seq_val(a[0]); if (IS_ERR(items)) return items; }
    else if (n > 1) { list *l = lnew(n); for (int i = 0; i < n; i++) lpush(l, a[i]); items = vlist(l); }
    else return argerr(ismax ? "max" : "min", "expected at least 1 argument, got 0");
    list *l = LST(items);
    if (!l->n) { if (dflt) return *dflt; return raise3(C_ValueError, ismax ? "max" : "min", "() arg is an empty sequence", ""); }
    val best = l->a[0], bestk = best;
    if (key && key->t != T_NONE) { val x[1] = { best }; bestk = call_val(*key, x, 1, 0, 0, 0); if (IS_ERR(bestk)) return bestk; }
    for (int i = 1; i < l->n; i++) {
        val k = l->a[i];
        if (key && key->t != T_NONE) { val x[1] = { l->a[i] }; k = call_val(*key, x, 1, 0, 0, 0); if (IS_ERR(k)) return k; }
        val c = compare_op(ismax ? CMP_GT : CMP_LT, k, bestk); if (IS_ERR(c)) return c;
        if (truthy(c)) { best = l->a[i]; bestk = k; }
    }
    return best;
}

static val g_rng_seed_val;
static u32 rng_state = 2463534242u;
static u32 rng_next(void) { u32 x = rng_state; x ^= x << 13; x ^= x >> 17; x ^= x << 5; rng_state = x; return x; }
static double rng_double(void) { return (double)(rng_next() >> 6) / 67108864.0; }

static val num_arg(val v, double *d, const char *fn) {
    if (!is_num(v)) return raise3(C_TypeError, "must be real number, not ", type_name(v), fn[0] ? "" : "");
    *d = to_d(v); return NONE_V;
}

static val dict_from_args(val *a, int n, str **kn, val *kv, int nk) {
    dict *d = dnew();
    if (n > 1) return raise_(C_TypeError, "dict expected at most 1 argument");
    if (n == 1) {
        if (a[0].t == T_DICT) { dict *s = DCT(a[0]); for (int i = 0; i < s->used; i++) if (s->k[i].t != T_ERR) dset(d, s->k[i], s->v[i]); }
        else {
            val l = to_seq_val(a[0]); if (IS_ERR(l)) return l;
            for (int i = 0; i < LST(l)->n; i++) {
                val p = to_list_val(LST(l)->a[i]); if (IS_ERR(p)) return p;
                if (LST(p)->n != 2) return raise_(C_ValueError, "dictionary update sequence element has wrong length");
                if (!dset(d, LST(p)->a[0], LST(p)->a[1])) return raise3(C_TypeError, "unhashable type: '", type_name(LST(p)->a[0]), "'");
            }
        }
    }
    for (int i = 0; i < nk; i++) dset(d, vp(T_STR, kn[i]), kv[i]);
    return vp(T_DICT, d);
}

static val call_builtin(int id, val *a, int n, str **kn, val *kv, int nk) {
    switch (id) {
    case B_print: {
        val *sepv = kwget(kn, kv, nk, "sep"), *endv = kwget(kn, kv, nk, "end");
        const char *sep = " "; int sepl = 1, endl = 1; const char *end = "\n";
        if (sepv && sepv->t == T_STR) { sep = STR(*sepv)->s; sepl = STR(*sepv)->len; }
        if (endv && endv->t == T_STR) { end = STR(*endv)->s; endl = STR(*endv)->len; }
        for (int i = 0; i < n; i++) { if (i) emit(sep, sepl); if (write_val(a[i], 0)) return ERRV; }
        emit(end, endl);
        return NONE_V;
    }
    case B_input: {
        if (n > 1) return argerr("input", "takes at most 1 argument");
        if (n == 1) { if (write_val(a[0], 0)) return ERRV; }
        out_flush();
        char buf[512];
        int r = merden_read_line(buf, (int)sizeof buf);
        if (r < 0) return raise_(C_EOFError, "EOF when reading a line");
        buf[r < 511 ? r : 511] = 0;
        return vstr(buf, slen(buf));
    }
    case B_len: {
        NEED(1, 1);
        switch (a[0].t) {
        case T_STR: return vint(STR(a[0])->len);
        case T_LIST: case T_TUPLE: return vint(LST(a[0])->n);
        case T_DICT: case T_SET: return vint(DCT(a[0])->live);
        case T_RANGE: return range_len_val((range_t *)a[0].p);
        case T_INST: { val *m = cls_lookup(cls_of(a[0]), S_len); if (m) { val x[1] = { a[0] }; val r = call_val(*m, x, 1, 0, 0, 0); if (IS_ERR(r)) return r; if (!is_int(r)) return raise_(C_TypeError, "'" "__len__' should return an integer"); return vint(r.i); } }
        }
        return raise3(C_TypeError, "object of type '", type_name(a[0]), "' has no len()");
    }
    case B_range: {
        i64 s = 0, e, st = 1; NEED(1, 3);
        for (int i = 0; i < n; i++) if (!is_int(a[i])) return raise3(C_TypeError, "'", type_name(a[i]), "' object cannot be interpreted as an integer");
        if (n == 1) e = a[0].i; else { s = a[0].i; e = a[1].i; if (n == 3) st = a[2].i; }
        if (st == 0) return raise_(C_ValueError, "range() arg 3 must not be zero");
        range_t *r = (range_t *)amalloc(sizeof(range_t)); r->a = s; r->b = e; r->c = st;
        return vp(T_RANGE, r);
    }
    case B_int: { if (n == 0) return vint(0); NEED(1, 2); return to_int_val(a[0], n == 2 ? &a[1] : 0); }
    case B_float:
        if (n == 0) return vflt(0.0);
        NEED(1, 1);
        if (a[0].t == T_STR) return parse_float_str(STR(a[0]));
        if (is_num(a[0])) return vflt(to_d(a[0]));
        if (a[0].t == T_INST) { val *m = cls_lookup(cls_of(a[0]), snew("__float__", 9)); if (m) { val x[1] = { a[0] }; return call_val(*m, x, 1, 0, 0, 0); } }
        return raise3(C_TypeError, "float() argument must be a string or a number, not '", type_name(a[0]), "'");
    case B_str: if (n == 0) return vcs(""); NEED(1, 1); return to_str_val(a[0], 0);
    case B_repr: case B_ascii: NEED(1, 1); return to_str_val(a[0], 1);
    case B_bool: if (n == 0) return vbool(0); NEED(1, 1); return vbool(truthy(a[0]));
    case B_list: if (n == 0) return vlist(lnew(4)); NEED(1, 1); return to_list_val(a[0]);
    case B_tuple: { if (n == 0) return vtuple(lnew(1)); NEED(1, 1); val l = to_list_val(a[0]); if (IS_ERR(l)) return l; return vtuple(LST(l)); }
    case B_dict: return dict_from_args(a, n, kn, kv, nk);
    case B_set: case B_frozenset: {
        dict *d = dnew(); NEED(0, 1);
        if (n == 1) {
            val l = to_seq_val(a[0]); if (IS_ERR(l)) return l;
            for (int i = 0; i < LST(l)->n; i++) if (!dset(d, LST(l)->a[i], NONE_V)) return raise3(C_TypeError, "unhashable type: '", type_name(LST(l)->a[i]), "'");
        }
        return vp(T_SET, d);
    }
    case B_abs: {
        NEED(1, 1);
        if (a[0].t == T_FLOAT) return vflt(a[0].d < 0 ? -a[0].d : (a[0].d == 0 ? 0.0 : a[0].d));
        if (is_int(a[0])) return vint(a[0].i < 0 ? -a[0].i : a[0].i);
        if (a[0].t == T_INST) { val *m = cls_lookup(cls_of(a[0]), snew("__abs__", 7)); if (m) { val x[1] = { a[0] }; return call_val(*m, x, 1, 0, 0, 0); } }
        return raise3(C_TypeError, "bad operand type for abs(): '", type_name(a[0]), "'");
    }
    case B_min: case B_max: return minmax(id, a, n, kn, kv, nk);
    case B_sum: {
        NEED(1, 2);
        val acc = n == 2 ? a[1] : vint(0);
        val l = to_seq_val(a[0]); if (IS_ERR(l)) return l;
        for (int i = 0; i < LST(l)->n; i++) { acc = binop(OP_ADD, acc, LST(l)->a[i]); if (IS_ERR(acc)) return acc; }
        return acc;
    }
    case B_sorted: {
        NEED(1, 1);
        val l = to_list_val(a[0]); if (IS_ERR(l)) return l;
        val *key = kwget(kn, kv, nk, "key"), *rev = kwget(kn, kv, nk, "reverse");
        val r = sort_list(LST(l), key ? *key : NONE_V, rev && truthy(*rev)); if (IS_ERR(r)) return r;
        return l;
    }
    case B_reversed: {
        NEED(1, 1);
        val l = to_seq_val(a[0]); if (IS_ERR(l)) return l;
        list *s = LST(l), *r = lnew(s->n);
        for (int i = s->n - 1; i >= 0; i--) lpush(r, s->a[i]);
        return vlist(r);
    }
    case B_enumerate: {
        NEED(1, 2);
        val *sv = kwget(kn, kv, nk, "start"); i64 start = n == 2 ? a[1].i : (sv ? sv->i : 0);
        val l = to_seq_val(a[0]); if (IS_ERR(l)) return l;
        list *r = lnew(LST(l)->n);
        for (int i = 0; i < LST(l)->n; i++) { list *t = lnew(2); lpush(t, vint(start + i)); lpush(t, LST(l)->a[i]); lpush(r, vtuple(t)); }
        return vlist(r);
    }
    case B_zip: {
        if (n == 0) return vlist(lnew(1));
        list *ls[16]; int m = -1;
        if (n > 16) return raise_(C_TypeError, "zip() supports at most 16 arguments");
        for (int i = 0; i < n; i++) { val l = to_seq_val(a[i]); if (IS_ERR(l)) return l; ls[i] = LST(l); if (m < 0 || ls[i]->n < m) m = ls[i]->n; }
        list *r = lnew(m);
        for (int j = 0; j < m; j++) { list *t = lnew(n); for (int i = 0; i < n; i++) lpush(t, ls[i]->a[j]); lpush(r, vtuple(t)); }
        return vlist(r);
    }
    case B_map: {
        if (n < 2) return argerr("map", "must have at least two arguments");
        list *ls[8]; int m = -1; if (n > 8) return raise_(C_TypeError, "map() supports at most 7 iterables");
        for (int i = 1; i < n; i++) { val l = to_seq_val(a[i]); if (IS_ERR(l)) return l; ls[i] = LST(l); if (m < 0 || ls[i]->n < m) m = ls[i]->n; }
        list *r = lnew(m);
        for (int j = 0; j < m; j++) {
            val args[8]; for (int i = 1; i < n; i++) args[i - 1] = ls[i]->a[j];
            val v = call_val(a[0], args, n - 1, 0, 0, 0); if (IS_ERR(v)) return v; lpush(r, v);
        }
        return vlist(r);
    }
    case B_filter: {
        NEED(2, 2);
        val l = to_seq_val(a[1]); if (IS_ERR(l)) return l;
        list *r = lnew(8);
        for (int i = 0; i < LST(l)->n; i++) {
            val x = LST(l)->a[i], t;
            if (a[0].t == T_NONE) t = x; else { val args[1] = { x }; t = call_val(a[0], args, 1, 0, 0, 0); if (IS_ERR(t)) return t; }
            if (truthy(t)) lpush(r, x);
        }
        return vlist(r);
    }
    case B_isinstance: {
        NEED(2, 2);
        if (a[1].t == T_TUPLE) { for (int i = 0; i < LST(a[1])->n; i++) if (is_type_match(a[0], LST(a[1])->a[i])) return vbool(1); return vbool(0); }
        if (a[1].t != T_BUILTIN && a[1].t != T_CLASS) return raise_(C_TypeError, "isinstance() arg 2 must be a type or tuple of types");
        return vbool(is_type_match(a[0], a[1]));
    }
    case B_issubclass: {
        NEED(2, 2);
        if (a[0].t != T_CLASS || a[1].t != T_CLASS) return raise_(C_TypeError, "issubclass() arg 1 must be a class");
        return vbool(cls_sub((cls *)a[0].p, (cls *)a[1].p));
    }
    case B_hasattr: { NEED(2, 2); if (a[1].t != T_STR) return raise_(C_TypeError, "attribute name must be string"); val sv = g_exc; val r = getattr_val(a[0], snew(STR(a[1])->s, STR(a[1])->len)); if (IS_ERR(r)) { g_exc = sv; return vbool(0); } return vbool(1); }
    case B_getattr: {
        NEED(2, 3); if (a[1].t != T_STR) return raise_(C_TypeError, "attribute name must be string");
        val sv = g_exc; val r = getattr_val(a[0], snew(STR(a[1])->s, STR(a[1])->len));
        if (IS_ERR(r) && n == 3) { g_exc = sv; return a[2]; }
        return r;
    }
    case B_setattr: { NEED(3, 3); if (a[1].t != T_STR) return raise_(C_TypeError, "attribute name must be string"); val r = setattr_val(a[0], snew(STR(a[1])->s, STR(a[1])->len), a[2]); return IS_ERR(r) ? r : NONE_V; }
    case B_callable: NEED(1, 1); return vbool(a[0].t == T_FUNC || a[0].t == T_BUILTIN || a[0].t == T_BMETH || a[0].t == T_UMETH || a[0].t == T_CLASS || (a[0].t == T_INST && cls_lookup(cls_of(a[0]), S_call)));
    case B_type: {
        NEED(1, 1);
        switch (a[0].t) {
        case T_INT: return vbi(B_int);
        case T_BOOL: return vbi(B_bool);
        case T_FLOAT: return vbi(B_float);
        case T_STR: return vbi(B_str);
        case T_LIST: return vbi(B_list);
        case T_TUPLE: return vbi(B_tuple);
        case T_DICT: return vbi(B_dict);
        case T_SET: return vbi(B_set);
        case T_INST: return vp(T_CLASS, cls_of(a[0]));
        default: return vp(T_CLASS, cls_new(type_name(a[0]), C_object));
        }
    }
    case B_id: NEED(1, 1); return vint((i64)(uintptr_t)a[0].p ^ (a[0].t == T_INT ? a[0].i : 0));
    case B_hash: { NEED(1, 1); u32 h; if (!vhash(a[0], &h)) return raise3(C_TypeError, "unhashable type: '", type_name(a[0]), "'"); return vint((i64)(int32_t)h); }
    case B_round: NEED(1, 2); return builtin_round(a[0], n == 2 ? &a[1] : 0);
    case B_pow: {
        NEED(2, 3);
        if (n == 3) {
            if (!is_int(a[0]) || !is_int(a[1]) || !is_int(a[2])) return raise_(C_TypeError, "pow() 3rd argument not allowed unless all arguments are integers");
            if (a[2].i == 0) return raise_(C_ValueError, "pow() 3rd argument cannot be 0");
            if (a[1].i < 0) return raise_(C_ValueError, "pow() base not invertible");
            i64 base, m = a[2].i < 0 ? -a[2].i : a[2].i, r = 1, ex = a[1].i;
            idivmod(a[0].i, m, 0, &base);
            while (ex > 0) {
                if (ex & 1) { i64 t; if (mul_ovf(r, base, &t)) return raise_(C_OverflowError, OVF_MSG); idivmod(t, m, 0, &r); }
                ex >>= 1;
                if (ex) { i64 t; if (mul_ovf(base, base, &t)) return raise_(C_OverflowError, OVF_MSG); idivmod(t, m, 0, &base); }
            }
            return vint(r);
        }
        return binop(OP_POW, a[0], a[1]);
    }
    case B_divmod: {
        NEED(2, 2);
        val q = binop(OP_FDIV, a[0], a[1]); if (IS_ERR(q)) return q;
        val r = binop(OP_MOD, a[0], a[1]); if (IS_ERR(r)) return r;
        list *t = lnew(2); lpush(t, q); lpush(t, r); return vtuple(t);
    }
    case B_chr: { NEED(1, 1); if (!is_int(a[0])) return raise_(C_TypeError, "an integer is required"); if (a[0].i < 0 || a[0].i > 255) { if (a[0].i >= 0x410 && a[0].i <= 0x44F) { char c = (char)uni_to_1251((u32)a[0].i); return vstr(&c, 1); } return raise_(C_ValueError, "chr() arg not in range(256) (MerdenPy strings are 8-bit)"); } char c = (char)a[0].i; return vstr(&c, 1); }
    case B_ord: { NEED(1, 1); if (a[0].t != T_STR || STR(a[0])->len != 1) return raise_(C_TypeError, "ord() expected a character"); return vint(c1251_to_uni((u8)STR(a[0])->s[0])); }
    case B_hex: case B_bin: case B_oct: {
        NEED(1, 1); if (!is_int(a[0])) return raise3(C_TypeError, "'", type_name(a[0]), "' object cannot be interpreted as an integer");
        char sp[4] = { '#', id == B_hex ? 'x' : id == B_bin ? 'b' : 'o', 0 };
        return format_value(a[0], sp, 2);
    }
    case B_any: case B_all: {
        NEED(1, 1); val l = to_seq_val(a[0]); if (IS_ERR(l)) return l;
        for (int i = 0; i < LST(l)->n; i++) { int t = truthy(LST(l)->a[i]); if (id == B_any && t) return vbool(1); if (id == B_all && !t) return vbool(0); }
        return vbool(id == B_all);
    }
    case B_format: { NEED(1, 2); if (n == 1) return to_str_val(a[0], 0); if (a[1].t != T_STR) return raise_(C_TypeError, "format() argument 2 must be str"); return format_value(a[0], STR(a[1])->s, STR(a[1])->len); }
    case B_iter: { NEED(1, 1); if (a[0].t == T_INST) { val *m = cls_lookup(cls_of(a[0]), S_iter); if (m) { val x[1] = { a[0] }; return call_val(*m, x, 1, 0, 0, 0); } } return to_list_val(a[0]); }
    case B_next: {
        NEED(1, 2);
        if (a[0].t == T_INST) { val *m = cls_lookup(cls_of(a[0]), S_next); if (m) { val x[1] = { a[0] }; val r = call_val(*m, x, 1, 0, 0, 0); if (IS_ERR(r) && n == 2 && cls_sub(cls_of(g_exc), C_StopIteration)) return a[1]; return r; } }
        return raise3(C_TypeError, "'", type_name(a[0]), "' object is not an iterator");
    }
    case B_vars: { NEED(1, 1); if (a[0].t == T_INST) return vp(T_DICT, ((inst *)a[0].p)->attrs); return raise_(C_TypeError, "vars() argument must have __dict__ attribute"); }
    case B_exit: case B_quit: case B_sys_exit: {
        val e = make_exc(C_SystemExit, 0);
        if (n >= 1) lpush(LST(*dgets(((inst *)e.p)->attrs, S_args)), a[0]);
        if (n >= 1 && is_int(a[0])) g_exit_code = (int)a[0].i;
        g_exc = e; g_err_line = cur_line; g_unw_line = cur_line; g_ntb = 0;
        return ERRV;
    }
    case ID_EXC_INIT: {
        if (n < 1 || a[0].t != T_INST) return raise_(C_TypeError, "descriptor '__init__' requires an exception");
        list *t = lnew(n); for (int i = 1; i < n; i++) lpush(t, a[i]);
        dset_s(((inst *)a[0].p)->attrs, S_args, vtuple(t));
        return NONE_V;
    }
    /* ---- math ---- */
    case B_math_sqrt: case B_math_sin: case B_math_cos: case B_math_tan: case B_math_asin: case B_math_acos: case B_math_atan:
    case B_math_exp: case B_math_log2: case B_math_log10: case B_math_fabs: case B_math_degrees: case B_math_radians: {
        NEED(1, 1); double x; val r = num_arg(a[0], &x, ""); if (IS_ERR(r)) return r;
        switch (id) {
        case B_math_sqrt: if (x < 0) return raise_(C_ValueError, "math domain error"); return vflt(x_sqrt(x));
        case B_math_sin: return vflt(x_sin(x)); case B_math_cos: return vflt(x_cos(x)); case B_math_tan: return vflt(x_tan(x));
        case B_math_asin: if (x < -1 || x > 1) return raise_(C_ValueError, "math domain error"); return vflt(x_atan2(x, x_sqrt(1 - x * x)));
        case B_math_acos: if (x < -1 || x > 1) return raise_(C_ValueError, "math domain error"); return vflt(x_atan2(x_sqrt(1 - x * x), x));
        case B_math_atan: return vflt(x_atan(x));
        case B_math_exp: return vflt(x_exp(x));
        case B_math_log2: if (x <= 0) return raise_(C_ValueError, "math domain error"); return vflt(x_log2(x));
        case B_math_log10: if (x <= 0) return raise_(C_ValueError, "math domain error"); return vflt(x_log2(x) * LOG10_2);
        case B_math_fabs: return vflt(x < 0 ? -x : x);
        case B_math_degrees: return vflt(x * 57.29577951308232);
        default: return vflt(x * 0.017453292519943295);
        }
    }
    case B_math_log: {
        NEED(1, 2); double x, b = 0; val r = num_arg(a[0], &x, ""); if (IS_ERR(r)) return r;
        if (x <= 0) return raise_(C_ValueError, "math domain error");
        if (n == 2) { r = num_arg(a[1], &b, ""); if (IS_ERR(r)) return r; if (b <= 0 || b == 1) return raise_(C_ValueError, "math domain error"); return vflt(x_log2(x) / x_log2(b)); }
        return vflt(x_log(x));
    }
    case B_math_atan2: case B_math_pow: case B_math_fmod: case B_math_hypot: {
        NEED(2, 2); double x, y; val r = num_arg(a[0], &x, ""); if (IS_ERR(r)) return r; r = num_arg(a[1], &y, ""); if (IS_ERR(r)) return r;
        if (id == B_math_atan2) return vflt(x_atan2(x, y));
        if (id == B_math_pow) return vflt(x_pow(x, y));
        if (id == B_math_fmod) { if (y == 0) return raise_(C_ValueError, "math domain error"); return vflt(x_fmod(x, y)); }
        return vflt(x_sqrt(x * x + y * y));
    }
    case B_math_floor: case B_math_ceil: case B_math_trunc: {
        NEED(1, 1); if (is_int(a[0])) return vint(a[0].i);
        double x; val r = num_arg(a[0], &x, ""); if (IS_ERR(r)) return r;
        if (d_isnan(x) || d_isinf(x)) return raise_(C_ValueError, "cannot convert float to integer");
        double f = id == B_math_floor ? d_floor(x) : id == B_math_ceil ? d_ceil(x) : (x < 0 ? d_ceil(x) : d_floor(x));
        if (f >= 9.2e18 || f <= -9.2e18) return raise_(C_OverflowError, OVF_MSG);
        return vint((i64)f);
    }
    case B_math_isnan: case B_math_isinf: { NEED(1, 1); double x; val r = num_arg(a[0], &x, ""); if (IS_ERR(r)) return r; return vbool(id == B_math_isnan ? d_isnan(x) : d_isinf(x)); }
    case B_math_isclose: {
        NEED(2, 2); double x, y; val r = num_arg(a[0], &x, ""); if (IS_ERR(r)) return r; r = num_arg(a[1], &y, ""); if (IS_ERR(r)) return r;
        double d = x > y ? x - y : y - x, m = (x < 0 ? -x : x) > (y < 0 ? -y : y) ? (x < 0 ? -x : x) : (y < 0 ? -y : y);
        return vbool(d <= 1e-9 * m || d <= 0.0);
    }
    case B_math_gcd: {
        NEED(2, 2); if (!is_int(a[0]) || !is_int(a[1])) return raise_(C_TypeError, "gcd() requires integers");
        i64 x = a[0].i < 0 ? -a[0].i : a[0].i, y = a[1].i < 0 ? -a[1].i : a[1].i;
        while (y) { i64 t; idivmod(x, y, 0, &t); x = y; y = t; }
        return vint(x);
    }
    case B_math_factorial: {
        NEED(1, 1); if (!is_int(a[0])) return raise_(C_TypeError, "factorial() only accepts integral values");
        if (a[0].i < 0) return raise_(C_ValueError, "factorial() not defined for negative values");
        i64 r = 1; for (i64 i = 2; i <= a[0].i; i++) if (mul_ovf(r, i, &r)) return raise_(C_OverflowError, OVF_MSG);
        return vint(r);
    }
    case B_math_isqrt: {
        NEED(1, 1); if (!is_int(a[0])) return raise_(C_TypeError, "isqrt() requires an integer");
        if (a[0].i < 0) return raise_(C_ValueError, "isqrt() argument must be nonnegative");
        i64 x = (i64)x_sqrt((double)a[0].i);
        while (x * x > a[0].i) x--;
        while ((x + 1) * (x + 1) <= a[0].i) x++;
        return vint(x);
    }
    /* ---- random ---- */
    case B_random_seed: { if (n >= 1 && is_int(a[0])) rng_state = (u32)a[0].i * 2654435761u + 1; else rng_state = now_ms() * 2654435761u + 12345u; if (!rng_state) rng_state = 1; for (int i = 0; i < 4; i++) rng_next(); return NONE_V; }
    case B_random_random: return vflt(rng_double());
    case B_random_uniform: { NEED(2, 2); double x, y; val r = num_arg(a[0], &x, ""); if (IS_ERR(r)) return r; r = num_arg(a[1], &y, ""); if (IS_ERR(r)) return r; return vflt(x + (y - x) * rng_double()); }
    case B_random_randint: case B_random_randrange: {
        NEED(1, 3); i64 lo = 0, hi;
        if (!is_int(a[0]) || (n > 1 && !is_int(a[1]))) return raise_(C_TypeError, "integer arguments required");
        if (id == B_random_randint) { NEED(2, 2); lo = a[0].i; hi = a[1].i; }
        else if (n == 1) hi = a[0].i - 1; else { lo = a[0].i; hi = a[1].i - 1; }
        if (hi < lo) return raise_(C_ValueError, "empty range for randrange()");
        u64 span = (u64)(hi - lo) + 1, rem, r64 = ((u64)rng_next() << 32) | rng_next(); udivmod64(r64, span, &rem);
        return vint(lo + (i64)rem);
    }
    case B_random_choice: {
        NEED(1, 1); val l = to_seq_val(a[0]); if (IS_ERR(l)) return l;
        if (!LST(l)->n) return raise_(C_IndexError, "Cannot choose from an empty sequence");
        return LST(l)->a[rng_next() % (u32)LST(l)->n];
    }
    case B_random_shuffle: {
        NEED(1, 1); if (a[0].t != T_LIST) return raise_(C_TypeError, "shuffle() requires a list");
        list *l = LST(a[0]);
        for (int i = l->n - 1; i > 0; i--) { int j = (int)(rng_next() % (u32)(i + 1)); val t = l->a[i]; l->a[i] = l->a[j]; l->a[j] = t; }
        return NONE_V;
    }
    /* ---- time / sys ---- */
    case B_time_time: case B_time_perf_counter: return vflt((double)now_ms() / 1000.0);
    case B_time_sleep: {
        NEED(1, 1); double s; val r = num_arg(a[0], &s, ""); if (IS_ERR(r)) return r;
        if (s < 0) return raise_(C_ValueError, "sleep length must be non-negative");
        u32 total = (u32)(s * 1000.0), t0 = now_ms();
        out_flush();
        while (now_ms() - t0 < total) {
            if (task_sleep_ms) task_sleep_ms(10);
            if (poll_break()) return ERRV;
        }
        return NONE_V;
    }
    case B_sysout_write: { NEED(1, 1); if (a[0].t != T_STR) return raise_(C_TypeError, "write() argument must be str"); emit(STR(a[0])->s, STR(a[0])->len); return vint(STR(a[0])->len); }
    case B_sysout_flush: out_flush(); return NONE_V;
    }
    return raise_(C_NotImplementedError, "builtin not implemented");
}

/* ================================================================ methods of builtin types */
#define F_STR 1
#define F_LIST 2
#define F_DICT 4
#define F_SET 8
#define F_TUPLE 16
#define F_FLOAT 32
#define F_INT 64
#define METHODS(X) \
    X(upper, F_STR) X(lower, F_STR) X(strip, F_STR) X(lstrip, F_STR) X(rstrip, F_STR) X(split, F_STR) X(rsplit, F_STR) X(join, F_STR) \
    X(replace, F_STR) X(find, F_STR) X(rfind, F_STR) X(index, F_STR|F_LIST|F_TUPLE) X(rindex, F_STR) X(count, F_STR|F_LIST|F_TUPLE) \
    X(startswith, F_STR) X(endswith, F_STR) X(isdigit, F_STR) X(isalpha, F_STR) X(isalnum, F_STR) X(isspace, F_STR) X(isupper, F_STR) \
    X(islower, F_STR) X(title, F_STR) X(capitalize, F_STR) X(swapcase, F_STR) X(center, F_STR) X(ljust, F_STR) X(rjust, F_STR) \
    X(zfill, F_STR) X(format, F_STR) X(splitlines, F_STR) X(partition, F_STR) X(rpartition, F_STR) \
    X(append, F_LIST) X(extend, F_LIST) X(insert, F_LIST) X(pop, F_LIST|F_DICT|F_SET) X(remove, F_LIST|F_SET) X(sort, F_LIST) \
    X(reverse, F_LIST) X(copy, F_LIST|F_DICT|F_SET) X(clear, F_LIST|F_DICT|F_SET) \
    X(keys, F_DICT) X(values, F_DICT) X(items, F_DICT) X(get, F_DICT) X(setdefault, F_DICT) X(update, F_DICT|F_SET) X(popitem, F_DICT) \
    X(add, F_SET) X(discard, F_SET) X(union, F_SET) X(intersection, F_SET) X(difference, F_SET) X(symmetric_difference, F_SET) \
    X(issubset, F_SET) X(issuperset, F_SET) X(isdisjoint, F_SET) X(is_integer, F_FLOAT) X(bit_length, F_INT)
enum {
#define X(n, f) M_##n,
    METHODS(X)
#undef X
    M__COUNT
};
static const char *const method_names[] = {
#define X(n, f) #n,
    METHODS(X)
#undef X
};
static const u8 method_mask[] = {
#define X(n, f) (f),
    METHODS(X)
#undef X
};
static int method_id(str *name) {
    for (int i = 0; i < M__COUNT; i++) if (seq(method_names[i], name->s)) return i;
    return -1;
}
static int meth_ok(val o, int id) {
    int f = o.t == T_STR ? F_STR : o.t == T_LIST ? F_LIST : o.t == T_DICT ? F_DICT : o.t == T_SET ? F_SET : o.t == T_TUPLE ? F_TUPLE :
            o.t == T_FLOAT ? F_FLOAT : (o.t == T_INT || o.t == T_BOOL) ? F_INT : 0;
    return id >= 0 && id < M__COUNT && (method_mask[id] & f);
}

/* cp1251 aware character classes */
static int c_upper(u8 c) { return (c >= 'A' && c <= 'Z') || (c >= 0xC0) || c == 0xA8 || c == 0xAA || c == 0xB2 || c == 0xAF || c == 0xA5 || c == 0xA1; }
static int c_lower(u8 c) { return (c >= 'a' && c <= 'z') || c == 0xB8 || c == 0xBA || c == 0xB3 || c == 0xBF || c == 0xB4 || c == 0xA2; }
static int c_alpha(u8 c) { return c_upper(c) || c_lower(c) || (c >= 0xE0); }
static u8 c_to_upper(u8 c) {
    if (c >= 'a' && c <= 'z') return (u8)(c - 32);
    if (c >= 0xE0) return (u8)(c - 32);
    switch (c) { case 0xB8: return 0xA8; case 0xBA: return 0xAA; case 0xB3: return 0xB2; case 0xBF: return 0xAF; case 0xB4: return 0xA5; case 0xA2: return 0xA1; }
    return c;
}
static u8 c_to_lower(u8 c) {
    if (c >= 'A' && c <= 'Z') return (u8)(c + 32);
    if (c >= 0xC0 && c < 0xE0) return (u8)(c + 32);
    switch (c) { case 0xA8: return 0xB8; case 0xAA: return 0xBA; case 0xB2: return 0xB3; case 0xAF: return 0xBF; case 0xA5: return 0xB4; case 0xA1: return 0xA2; }
    return c;
}
static int c_space(u8 c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == 11 || c == 12; }

static int str_find(str *h, str *nd, int start, int end, int rev) {
    if (end > h->len) end = h->len; if (start < 0) start = 0;
    if (nd->len > end - start) return -1;
    if (!rev) { for (int i = start; i + nd->len <= end; i++) if (memcmp(h->s + i, nd->s, (size_t)nd->len) == 0) return i; }
    else { for (int i = end - nd->len; i >= start; i--) if (memcmp(h->s + i, nd->s, (size_t)nd->len) == 0) return i; }
    return -1;
}

static val str_format(str *f, val *a, int n, str **kn, val *kv, int nk, int depth);

static val field_lookup(const char *name, int nl, val *a, int n, str **kn, val *kv, int nk, int *auto_idx) {
    int i = 0; val cur;
    int s = 0; while (i < nl && name[i] != '.' && name[i] != '[') i++;
    if (i == 0) { if (*auto_idx >= n) return raise_(C_IndexError, "Replacement index out of range for positional args tuple"); cur = a[(*auto_idx)++]; }
    else if (name[0] >= '0' && name[0] <= '9') {
        int idx = 0; for (int k = 0; k < i; k++) idx = idx * 10 + (name[k] - '0');
        if (idx >= n) return raise_(C_IndexError, "Replacement index out of range for positional args tuple");
        cur = a[idx];
    } else {
        int found = 0; cur = NONE_V;
        for (int k = 0; k < nk; k++) if (kn[k]->len == i && memcmp(kn[k]->s, name, (size_t)i) == 0) { cur = kv[k]; found = 1; break; }
        if (!found) { sb_t sb = {0, 0, 0}; sb_add(&sb, name, i); return raise3(C_KeyError, "'", sb.p, "'"); }
    }
    (void)s;
    while (i < nl) {
        if (name[i] == '.') {
            int j = i + 1; while (j < nl && name[j] != '.' && name[j] != '[') j++;
            cur = getattr_val(cur, snew(name + i + 1, j - i - 1)); if (IS_ERR(cur)) return cur;
            i = j;
        } else if (name[i] == '[') {
            int j = i + 1; while (j < nl && name[j] != ']') j++;
            int num = 1; for (int k = i + 1; k < j; k++) if (name[k] < '0' || name[k] > '9') num = 0;
            val key;
            if (num && j > i + 1) { i64 v = 0; for (int k = i + 1; k < j; k++) v = v * 10 + (name[k] - '0'); key = vint(v); } else key = vstr(name + i + 1, j - i - 1);
            cur = getitem_val(cur, key); if (IS_ERR(cur)) return cur;
            i = j + 1;
        } else break;
    }
    return cur;
}

static val str_format(str *f, val *a, int n, str **kn, val *kv, int nk, int depth) {
    sb_t sb = {0, 0, 0}; int auto_idx = 0;
    if (depth > 2) return raise_(C_ValueError, "Max string recursion exceeded");
    for (int i = 0; i < f->len; i++) {
        char c = f->s[i];
        if (c == '{' && i + 1 < f->len && f->s[i + 1] == '{') { sb_lit(&sb, "{"); i++; continue; }
        if (c == '}') { if (i + 1 < f->len && f->s[i + 1] == '}') { sb_lit(&sb, "}"); i++; continue; } return raise_(C_ValueError, "Single '}' encountered in format string"); }
        if (c != '{') { sb_add(&sb, &c, 1); continue; }
        int j = i + 1, d = 1;
        while (j < f->len && d) { if (f->s[j] == '{') d++; else if (f->s[j] == '}') { d--; if (!d) break; } j++; }
        if (j >= f->len) return raise_(C_ValueError, "expected '}' before end of string");
        const char *fld = f->s + i + 1; int fl = j - i - 1;
        int colon = -1, bang = -1, br = 0;
        for (int k = 0; k < fl; k++) {
            if (fld[k] == '[') br++; else if (fld[k] == ']') br--;
            else if (!br && fld[k] == '!' && bang < 0 && colon < 0) bang = k;
            else if (!br && fld[k] == ':') { colon = k; break; }
        }
        int nl = bang >= 0 ? bang : colon >= 0 ? colon : fl;
        val v = field_lookup(fld, nl, a, n, kn, kv, nk, &auto_idx); if (IS_ERR(v)) return v;
        if (bang >= 0) {
            char cv = bang + 1 < fl ? fld[bang + 1] : 's';
            v = to_str_val(v, cv == 'r' || cv == 'a'); if (IS_ERR(v)) return v;
        }
        if (colon >= 0) {
            str *spec = snew(fld + colon + 1, fl - colon - 1);
            val sv2 = vp(T_STR, spec);
            if (spec->len && (memcmp(spec->s, "{", 1) == 0 || 1)) {
                int hasb = 0; for (int k = 0; k < spec->len; k++) if (spec->s[k] == '{') hasb = 1;
                if (hasb) { sv2 = str_format(spec, a, n, kn, kv, nk, depth + 1); if (IS_ERR(sv2)) return sv2; }
            }
            val r = format_value(v, STR(sv2)->s, STR(sv2)->len); if (IS_ERR(r)) return r;
            sb_add(&sb, STR(r)->s, STR(r)->len);
        } else {
            val s = to_str_val(v, 0); if (IS_ERR(s)) return s;
            sb_add(&sb, STR(s)->s, STR(s)->len);
        }
        i = j;
    }
    return vstr_sb(&sb);
}

static val str_percent(val fmtv, val args) {
    str *f = STR(fmtv); sb_t sb = {0, 0, 0};
    val *items; int ni, ai = 0; val one[1];
    int is_map = args.t == T_DICT;
    if (args.t == T_TUPLE) { items = LST(args)->a; ni = LST(args)->n; } else { one[0] = args; items = one; ni = 1; }
    for (int i = 0; i < f->len; i++) {
        char c = f->s[i];
        if (c != '%') { sb_add(&sb, &c, 1); continue; }
        i++; if (i >= f->len) return raise_(C_ValueError, "incomplete format");
        if (f->s[i] == '%') { sb_lit(&sb, "%"); continue; }
        val key_val = NONE_V; int have_key = 0;
        if (f->s[i] == '(') {
            int j = i + 1; while (j < f->len && f->s[j] != ')') j++;
            if (j >= f->len) return raise_(C_ValueError, "incomplete format key");
            if (!is_map) return raise_(C_TypeError, "format requires a mapping");
            val *r = dget(DCT(args), vstr(f->s + i + 1, j - i - 1));
            if (!r) return key_error(vstr(f->s + i + 1, j - i - 1));
            key_val = *r; have_key = 1; i = j + 1;
        }
        int left = 0, zero = 0, plus = 0, space = 0, alt = 0, width = 0, prec = -1;
        for (; i < f->len; i++) { char fc = f->s[i]; if (fc == '-') left = 1; else if (fc == '0') zero = 1; else if (fc == '+') plus = 1; else if (fc == ' ') space = 1; else if (fc == '#') alt = 1; else break; }
        if (i < f->len && f->s[i] == '*') { if (ai >= ni || !is_int(items[ai])) return raise_(C_TypeError, "* wants int"); width = (int)items[ai++].i; i++; if (width < 0) { left = 1; width = -width; } }
        else while (i < f->len && f->s[i] >= '0' && f->s[i] <= '9') width = width * 10 + (f->s[i++] - '0');
        if (i < f->len && f->s[i] == '.') { i++; prec = 0; if (i < f->len && f->s[i] == '*') { if (ai >= ni || !is_int(items[ai])) return raise_(C_TypeError, "* wants int"); prec = (int)items[ai++].i; i++; } else while (i < f->len && f->s[i] >= '0' && f->s[i] <= '9') prec = prec * 10 + (f->s[i++] - '0'); }
        while (i < f->len && (f->s[i] == 'l' || f->s[i] == 'h')) i++;
        if (i >= f->len) return raise_(C_ValueError, "incomplete format");
        char conv = f->s[i];
        val v;
        if (have_key) v = key_val;
        else { if (ai >= ni) return raise_(C_TypeError, "not enough arguments for format string"); v = items[ai++]; }
        char spec[40]; int sp = 0;
        int numconv = conv == 'd' || conv == 'i' || conv == 'u' || conv == 'x' || conv == 'X' || conv == 'o' || conv == 'f' || conv == 'F' || conv == 'e' || conv == 'E' || conv == 'g' || conv == 'G';
        if (zero && !left && numconv) { spec[sp++] = '0'; spec[sp++] = '='; zero = 0; }
        else spec[sp++] = left ? '<' : '>';
        if (plus) spec[sp++] = '+'; else if (space) spec[sp++] = ' ';
        if (alt) spec[sp++] = '#';
        if (width) sp += fmt_i64(width, spec + sp);
        if (prec >= 0 && conv != 'd' && conv != 'i' && conv != 'u') { spec[sp++] = '.'; sp += fmt_i64(prec, spec + sp); }
        val s;
        switch (conv) {
        case 's': case 'r': case 'a': {
            val t = to_str_val(v, conv != 's'); if (IS_ERR(t)) return t;
            spec[sp++] = 's'; s = format_value(t, spec, sp); break;
        }
        case 'c': {
            val t = v; if (is_int(v)) { char ch = (char)v.i; t = vstr(&ch, 1); }
            spec[sp++] = 's'; s = format_value(t, spec, sp); break;
        }
        case 'd': case 'i': case 'u': {
            val iv = v; if (v.t == T_FLOAT) { iv = to_int_val(v, 0); if (IS_ERR(iv)) return iv; }
            if (!is_int(iv)) return raise3(C_TypeError, "%d format: a real number is required, not ", type_name(v), "");
            if (prec >= 0) { /* minimum digits */ }
            spec[sp++] = 'd'; s = format_value(vint(iv.i), spec, sp); break;
        }
        case 'x': case 'X': case 'o': case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': {
            val nv = v; if (conv == 'x' || conv == 'X' || conv == 'o') { if (v.t == T_FLOAT) return raise_(C_TypeError, "%x format: an integer is required, not float"); }
            if (!is_num(nv)) return raise3(C_TypeError, "must be real number, not ", type_name(v), "");
            spec[sp++] = conv; s = format_value(v.t == T_BOOL ? vint(v.i) : v, spec, sp); break;
        }
        default: return raise3(C_ValueError, "unsupported format character '", (char[]){conv, 0}, "'");
        }
        if (IS_ERR(s)) return s;
        sb_add(&sb, STR(s)->s, STR(s)->len);
    }
    if (!is_map && ai < ni && args.t == T_TUPLE) return raise_(C_TypeError, "not all arguments converted during string formatting");
    return vstr_sb(&sb);
}

static val strip_impl(str *s, val *chars, int left, int right) {
    int a = 0, b = s->len;
    for (;;) {
        int hit = 0;
        if (left && a < b) { u8 c = (u8)s->s[a]; int m = chars ? 0 : c_space(c); if (chars) for (int k = 0; k < STR(*chars)->len; k++) if (STR(*chars)->s[k] == (char)c) m = 1; if (m) { a++; hit = 1; } }
        if (right && a < b) { u8 c = (u8)s->s[b - 1]; int m = chars ? 0 : c_space(c); if (chars) for (int k = 0; k < STR(*chars)->len; k++) if (STR(*chars)->s[k] == (char)c) m = 1; if (m) { b--; hit = 1; } }
        if (!hit) break;
    }
    return vstr(s->s + a, b - a);
}

static val str_pad(str *s, i64 w, char fill, int mode) {     /* 0 ljust, 1 rjust, 2 center */
    if (w <= s->len) return vp(T_STR, s);
    int pad = (int)w - s->len, lp = mode == 1 ? pad : mode == 2 ? pad / 2 + (pad & w & 1) : 0, rp = pad - lp;
    if (mode == 2) { lp = pad / 2; rp = pad - lp; }
    sb_t sb = {0, 0, 0};
    for (int i = 0; i < lp; i++) sb_add(&sb, &fill, 1);
    sb_add(&sb, s->s, s->len);
    for (int i = 0; i < rp; i++) sb_add(&sb, &fill, 1);
    return vstr_sb(&sb);
}

static val call_bmeth(val self, int id, val *a, int n, str **kn, val *kv, int nk) {
    if (!meth_ok(self, id)) return raise3(C_AttributeError, "'", type_name(self), "' object has no such method");
    const char *mn = method_names[id];
#define ARGS(lo, hi) do { if (n < (lo) || n > (hi)) return argerr(mn, "takes a different number of arguments"); } while (0)
    switch (self.t) {
    case T_STR: {
        str *s = STR(self);
        switch (id) {
        case M_upper: case M_lower: case M_swapcase: case M_capitalize: case M_title: {
            ARGS(0, 0); char *o = (char *)amalloc((size_t)s->len + 1); int start = 1;
            for (int i = 0; i < s->len; i++) {
                u8 c = (u8)s->s[i];
                if (id == M_upper) c = c_to_upper(c); else if (id == M_lower) c = c_to_lower(c);
                else if (id == M_swapcase) c = c_upper(c) ? c_to_lower(c) : c_to_upper(c);
                else if (id == M_capitalize) c = i == 0 ? c_to_upper(c) : c_to_lower(c);
                else { c = start ? c_to_upper(c) : c_to_lower(c); start = !c_alpha(c); }
                o[i] = (char)c;
            }
            return vstr(o, s->len);
        }
        case M_strip: case M_lstrip: case M_rstrip: { ARGS(0, 1); val *ch = n ? &a[0] : 0; if (ch && ch->t != T_STR) { if (ch->t == T_NONE) ch = 0; else return raise_(C_TypeError, "strip arg must be None or str"); } return strip_impl(s, ch, id != M_rstrip, id != M_lstrip); }
        case M_split: case M_rsplit: {
            ARGS(0, 2);
            val *sepv = n >= 1 ? &a[0] : kwget(kn, kv, nk, "sep"), *mv = n >= 2 ? &a[1] : kwget(kn, kv, nk, "maxsplit");
            i64 maxs = mv && is_int(*mv) ? mv->i : -1; list *r = lnew(8);
            if (!sepv || sepv->t == T_NONE) {
                int i = 0; i64 cnt = 0;
                while (i < s->len) {
                    while (i < s->len && c_space((u8)s->s[i])) i++;
                    if (i >= s->len) break;
                    if (maxs >= 0 && cnt >= maxs) { int e2 = s->len; while (e2 > i && c_space((u8)s->s[e2 - 1])) e2--; lpush(r, vstr(s->s + i, e2 - i)); i = s->len; break; }
                    int j = i; while (j < s->len && !c_space((u8)s->s[j])) j++;
                    lpush(r, vstr(s->s + i, j - i)); cnt++; i = j;
                }
                return vlist(r);
            }
            if (sepv->t != T_STR) return raise_(C_TypeError, "must be str or None");
            str *sep = STR(*sepv); if (!sep->len) return raise_(C_ValueError, "empty separator");
            if (id == M_rsplit && maxs >= 0) {
                int end = s->len; i64 cnt = 0; list *tmp = lnew(8);
                while (cnt < maxs) { int p = str_find(s, sep, 0, end, 1); if (p < 0) break; lpush(tmp, vstr(s->s + p + sep->len, end - p - sep->len)); end = p; cnt++; }
                lpush(tmp, vstr(s->s, end));
                for (int i = tmp->n - 1; i >= 0; i--) lpush(r, tmp->a[i]);
                return vlist(r);
            }
            int start = 0; i64 cnt = 0;
            for (;;) {
                int p = (maxs >= 0 && cnt >= maxs) ? -1 : str_find(s, sep, start, s->len, 0);
                if (p < 0) { lpush(r, vstr(s->s + start, s->len - start)); break; }
                lpush(r, vstr(s->s + start, p - start)); start = p + sep->len; cnt++;
            }
            return vlist(r);
        }
        case M_join: {
            ARGS(1, 1); val l = to_seq_val(a[0]); if (IS_ERR(l)) return l;
            sb_t sb = {0, 0, 0};
            for (int i = 0; i < LST(l)->n; i++) {
                val x = LST(l)->a[i];
                if (x.t != T_STR) { char b[24]; fmt_i64(i, b); return raise3(C_TypeError, "sequence item ", b, (char *)(x.t == T_INT ? ": expected str instance, int found" : ": expected str instance")); }
                if (i) sb_add(&sb, s->s, s->len);
                sb_add(&sb, STR(x)->s, STR(x)->len);
            }
            return vstr_sb(&sb);
        }
        case M_replace: {
            ARGS(2, 3); if (a[0].t != T_STR || a[1].t != T_STR) return raise_(C_TypeError, "replace() arguments must be str");
            str *o = STR(a[0]), *nw = STR(a[1]); i64 maxc = n == 3 && is_int(a[2]) ? a[2].i : -1, cnt = 0;
            sb_t sb = {0, 0, 0}; int i = 0;
            if (!o->len) {
                for (i = 0; i <= s->len; i++) { if (maxc < 0 || cnt < maxc) { sb_add(&sb, nw->s, nw->len); cnt++; } if (i < s->len) sb_add(&sb, &s->s[i], 1); }
                return vstr_sb(&sb);
            }
            while (i < s->len) {
                if ((maxc < 0 || cnt < maxc) && i + o->len <= s->len && memcmp(s->s + i, o->s, (size_t)o->len) == 0) { sb_add(&sb, nw->s, nw->len); i += o->len; cnt++; }
                else { sb_add(&sb, &s->s[i], 1); i++; }
            }
            return vstr_sb(&sb);
        }
        case M_find: case M_rfind: case M_index: case M_rindex: case M_count: case M_startswith: case M_endswith: {
            ARGS(1, 3);
            i64 st = 0, en = s->len;
            if (n >= 2 && is_int(a[1])) { st = a[1].i; if (st < 0) { st += s->len; if (st < 0) st = 0; } }
            if (n >= 3 && is_int(a[2])) { en = a[2].i; if (en < 0) { en += s->len; if (en < 0) en = 0; } if (en > s->len) en = s->len; }
            if (id == M_startswith || id == M_endswith) {
                list tl; val *cands; int nc;
                if (a[0].t == T_TUPLE) { cands = LST(a[0])->a; nc = LST(a[0])->n; } else { tl.a = a; nc = 1; cands = a; }
                for (int k = 0; k < nc; k++) {
                    if (cands[k].t != T_STR) return raise_(C_TypeError, "startswith/endswith first arg must be str or a tuple of str");
                    str *p = STR(cands[k]);
                    if (id == M_startswith) { if (st + p->len <= en && memcmp(s->s + st, p->s, (size_t)p->len) == 0) return vbool(1); }
                    else if (en - p->len >= st && memcmp(s->s + en - p->len, p->s, (size_t)p->len) == 0) return vbool(1);
                }
                return vbool(0);
            }
            if (a[0].t != T_STR) return raise3(C_TypeError, "must be str, not ", type_name(a[0]), "");
            str *nd = STR(a[0]);
            if (id == M_count) {
                if (!nd->len) return vint(en - st + 1);
                i64 c = 0; int i = (int)st;
                while (i + nd->len <= en) { if (memcmp(s->s + i, nd->s, (size_t)nd->len) == 0) { c++; i += nd->len; } else i++; }
                return vint(c);
            }
            int p = str_find(s, nd, (int)st, (int)en, id == M_rfind || id == M_rindex);
            if (p < 0 && (id == M_index || id == M_rindex)) return raise_(C_ValueError, "substring not found");
            return vint(p);
        }
        case M_isdigit: { ARGS(0, 0); if (!s->len) return vbool(0); for (int i = 0; i < s->len; i++) if (s->s[i] < '0' || s->s[i] > '9') return vbool(0); return vbool(1); }
        case M_isalpha: { ARGS(0, 0); if (!s->len) return vbool(0); for (int i = 0; i < s->len; i++) if (!c_alpha((u8)s->s[i])) return vbool(0); return vbool(1); }
        case M_isalnum: { ARGS(0, 0); if (!s->len) return vbool(0); for (int i = 0; i < s->len; i++) if (!c_alpha((u8)s->s[i]) && !(s->s[i] >= '0' && s->s[i] <= '9')) return vbool(0); return vbool(1); }
        case M_isspace: { ARGS(0, 0); if (!s->len) return vbool(0); for (int i = 0; i < s->len; i++) if (!c_space((u8)s->s[i])) return vbool(0); return vbool(1); }
        case M_isupper: case M_islower: {
            ARGS(0, 0); int any = 0;
            for (int i = 0; i < s->len; i++) { u8 c = (u8)s->s[i]; if (c_upper(c)) { if (id == M_islower) return vbool(0); any = 1; } else if (c_lower(c)) { if (id == M_isupper) return vbool(0); any = 1; } }
            return vbool(any);
        }
        case M_center: case M_ljust: case M_rjust: {
            ARGS(1, 2); if (!is_int(a[0])) return raise_(C_TypeError, "width must be an integer");
            char fill = ' '; if (n == 2) { if (a[1].t != T_STR || STR(a[1])->len != 1) return raise_(C_TypeError, "The fill character must be exactly one character long"); fill = STR(a[1])->s[0]; }
            return str_pad(s, a[0].i, fill, id == M_ljust ? 0 : id == M_rjust ? 1 : 2);
        }
        case M_zfill: {
            ARGS(1, 1); if (!is_int(a[0])) return raise_(C_TypeError, "width must be an integer");
            if (a[0].i <= s->len) return self;
            sb_t sb = {0, 0, 0}; int i = 0;
            if (s->len && (s->s[0] == '-' || s->s[0] == '+')) { sb_add(&sb, s->s, 1); i = 1; }
            for (i64 k = 0; k < a[0].i - s->len; k++) sb_lit(&sb, "0");
            sb_add(&sb, s->s + i, s->len - i);
            return vstr_sb(&sb);
        }
        case M_format: return str_format(s, a, n, kn, kv, nk, 0);
        case M_splitlines: {
            ARGS(0, 1); list *r = lnew(8); int st = 0;
            for (int i = 0; i < s->len; i++) if (s->s[i] == '\n') { lpush(r, vstr(s->s + st, i - st)); st = i + 1; }
            if (st < s->len) lpush(r, vstr(s->s + st, s->len - st));
            return vlist(r);
        }
        case M_partition: case M_rpartition: {
            ARGS(1, 1); if (a[0].t != T_STR) return raise_(C_TypeError, "must be str");
            str *sep = STR(a[0]); if (!sep->len) return raise_(C_ValueError, "empty separator");
            int p = str_find(s, sep, 0, s->len, id == M_rpartition);
            list *t = lnew(3);
            if (p < 0) { if (id == M_partition) { lpush(t, self); lpush(t, vcs("")); lpush(t, vcs("")); } else { lpush(t, vcs("")); lpush(t, vcs("")); lpush(t, self); } }
            else { lpush(t, vstr(s->s, p)); lpush(t, a[0]); lpush(t, vstr(s->s + p + sep->len, s->len - p - sep->len)); }
            return vtuple(t);
        }
        }
        break;
    }
    case T_LIST: case T_TUPLE: {
        list *l = LST(self);
        switch (id) {
        case M_append: ARGS(1, 1); lpush(l, a[0]); return NONE_V;
        case M_extend: { ARGS(1, 1); val x = to_seq_val(a[0]); if (IS_ERR(x)) return x; int cnt = LST(x)->n; for (int i = 0; i < cnt; i++) lpush(l, LST(x)->a[i]); return NONE_V; }
        case M_insert: {
            ARGS(2, 2); if (!is_int(a[0])) return raise_(C_TypeError, "insert() index must be an integer");
            i64 p = a[0].i; if (p < 0) { p += l->n; if (p < 0) p = 0; } if (p > l->n) p = l->n;
            lpush(l, NONE_V); memmove(&l->a[p + 1], &l->a[p], sizeof(val) * (size_t)(l->n - 1 - (int)p)); l->a[p] = a[1]; return NONE_V;
        }
        case M_pop: {
            ARGS(0, 1); if (!l->n) return raise_(C_IndexError, "pop from empty list");
            int i = l->n - 1; if (n == 1) { if (!is_int(a[0])) return raise_(C_TypeError, "pop index must be an integer"); i = norm_index(a[0].i, l->n); if (i < 0) return raise_(C_IndexError, "pop index out of range"); }
            val r = l->a[i]; memmove(&l->a[i], &l->a[i + 1], sizeof(val) * (size_t)(l->n - i - 1)); l->n--; return r;
        }
        case M_remove: {
            ARGS(1, 1);
            for (int i = 0; i < l->n; i++) if (veq(l->a[i], a[0])) { memmove(&l->a[i], &l->a[i + 1], sizeof(val) * (size_t)(l->n - i - 1)); l->n--; return NONE_V; }
            return raise_(C_ValueError, "list.remove(x): x not in list");
        }
        case M_index: {
            ARGS(1, 3); int st = n >= 2 && is_int(a[1]) ? (int)a[1].i : 0;
            for (int i = st; i < l->n; i++) if (veq(l->a[i], a[0])) return vint(i);
            return raise_(C_ValueError, "value is not in list");
        }
        case M_count: { ARGS(1, 1); int c = 0; for (int i = 0; i < l->n; i++) if (veq(l->a[i], a[0])) c++; return vint(c); }
        case M_sort: { ARGS(0, 0); val *key = kwget(kn, kv, nk, "key"), *rev = kwget(kn, kv, nk, "reverse"); val r = sort_list(l, key ? *key : NONE_V, rev && truthy(*rev)); return IS_ERR(r) ? r : NONE_V; }
        case M_reverse: { ARGS(0, 0); for (int i = 0, j = l->n - 1; i < j; i++, j--) { val t = l->a[i]; l->a[i] = l->a[j]; l->a[j] = t; } return NONE_V; }
        case M_copy: { ARGS(0, 0); list *r = lnew(l->n); for (int i = 0; i < l->n; i++) lpush(r, l->a[i]); return vlist(r); }
        case M_clear: ARGS(0, 0); l->n = 0; return NONE_V;
        }
        break;
    }
    case T_DICT: {
        dict *d = DCT(self);
        switch (id) {
        case M_keys: case M_values: case M_items: {
            ARGS(0, 0); list *r = lnew(d->live);
            for (int i = 0; i < d->used; i++) {
                if (d->k[i].t == T_ERR) continue;
                if (id == M_keys) lpush(r, d->k[i]); else if (id == M_values) lpush(r, d->v[i]);
                else { list *t = lnew(2); lpush(t, d->k[i]); lpush(t, d->v[i]); lpush(r, vtuple(t)); }
            }
            return vlist(r);
        }
        case M_get: { ARGS(1, 2); u32 h; if (!vhash(a[0], &h)) return raise3(C_TypeError, "unhashable type: '", type_name(a[0]), "'"); val *r = dget(d, a[0]); return r ? *r : (n == 2 ? a[1] : NONE_V); }
        case M_pop: {
            ARGS(1, 2); val *r = dget(d, a[0]);
            if (!r) { if (n == 2) return a[1]; return key_error(a[0]); }
            val v = *r; ddel(d, a[0]); return v;
        }
        case M_setdefault: { ARGS(1, 2); val *r = dget(d, a[0]); if (r) return *r; val v = n == 2 ? a[1] : NONE_V; if (!dset(d, a[0], v)) return raise3(C_TypeError, "unhashable type: '", type_name(a[0]), "'"); return v; }
        case M_update: {
            if (n > 1) return argerr("update", "expected at most 1 argument");
            if (n == 1) {
                val t = dict_from_args(a, 1, 0, 0, 0); if (IS_ERR(t)) return t;
                dict *s = DCT(t); for (int i = 0; i < s->used; i++) if (s->k[i].t != T_ERR) dset(d, s->k[i], s->v[i]);
            }
            for (int i = 0; i < nk; i++) dset(d, vp(T_STR, kn[i]), kv[i]);
            return NONE_V;
        }
        case M_clear: { ARGS(0, 0); dict *nd = dnew(); *d = *nd; return NONE_V; }
        case M_copy: { ARGS(0, 0); dict *r = dnew(); for (int i = 0; i < d->used; i++) if (d->k[i].t != T_ERR) dset(r, d->k[i], d->v[i]); return vp(T_DICT, r); }
        case M_popitem: {
            ARGS(0, 0); for (int i = d->used - 1; i >= 0; i--) if (d->k[i].t != T_ERR) { list *t = lnew(2); lpush(t, d->k[i]); lpush(t, d->v[i]); ddel(d, d->k[i]); return vtuple(t); }
            return raise_(C_KeyError, "popitem(): dictionary is empty");
        }
        }
        break;
    }
    case T_SET: {
        dict *d = DCT(self);
        switch (id) {
        case M_add: { ARGS(1, 1); if (!dset(d, a[0], NONE_V)) return raise3(C_TypeError, "unhashable type: '", type_name(a[0]), "'"); return NONE_V; }
        case M_remove: { ARGS(1, 1); if (!ddel(d, a[0])) return key_error(a[0]); return NONE_V; }
        case M_discard: { ARGS(1, 1); ddel(d, a[0]); return NONE_V; }
        case M_pop: { ARGS(0, 0); for (int i = 0; i < d->used; i++) if (d->k[i].t != T_ERR) { val k = d->k[i]; ddel(d, k); return k; } return raise_(C_KeyError, "pop from an empty set"); }
        case M_clear: { ARGS(0, 0); dict *nd = dnew(); *d = *nd; return NONE_V; }
        case M_copy: { ARGS(0, 0); dict *r = dnew(); for (int i = 0; i < d->used; i++) if (d->k[i].t != T_ERR) dset(r, d->k[i], NONE_V); return vp(T_SET, r); }
        case M_union: case M_intersection: case M_difference: case M_symmetric_difference: case M_update: {
            val acc = id == M_update ? self : self;
            if (id != M_update) { dict *r = dnew(); for (int i = 0; i < d->used; i++) if (d->k[i].t != T_ERR) dset(r, d->k[i], NONE_V); acc = vp(T_SET, r); }
            for (int k = 0; k < n; k++) {
                val other = a[k];
                if (other.t != T_SET) { val l = to_seq_val(other); if (IS_ERR(l)) return l; dict *od = dnew(); for (int i = 0; i < LST(l)->n; i++) dset(od, LST(l)->a[i], NONE_V); other = vp(T_SET, od); }
                int op = (id == M_union || id == M_update) ? OP_OR : id == M_intersection ? OP_AND : id == M_difference ? OP_SUB : OP_XOR;
                val r = set_binop(op, acc, other); if (IS_ERR(r)) return r;
                if (id == M_update) { *DCT(acc) = *DCT(r); } else acc = r;
            }
            return id == M_update ? NONE_V : acc;
        }
        case M_issubset: case M_issuperset: case M_isdisjoint: {
            ARGS(1, 1); val o = a[0]; if (o.t != T_SET) { val l = to_seq_val(o); if (IS_ERR(l)) return l; dict *od = dnew(); for (int i = 0; i < LST(l)->n; i++) dset(od, LST(l)->a[i], NONE_V); o = vp(T_SET, od); }
            dict *x = id == M_issuperset ? DCT(o) : d, *y = id == M_issuperset ? d : DCT(o);
            if (id == M_isdisjoint) { for (int i = 0; i < x->used; i++) if (x->k[i].t != T_ERR && dget(y, x->k[i])) return vbool(0); return vbool(1); }
            for (int i = 0; i < x->used; i++) if (x->k[i].t != T_ERR && !dget(y, x->k[i])) return vbool(0);
            return vbool(1);
        }
        }
        break;
    }
    case T_FLOAT: if (id == M_is_integer) return vbool(self.d == d_floor(self.d) && !d_isinf(self.d)); break;
    case T_INT: case T_BOOL: if (id == M_bit_length) { u64 u = self.i < 0 ? (u64)0 - (u64)self.i : (u64)self.i; int b = 0; while (u) { b++; u >>= 1; } return vint(b); } break;
    }
    return raise3(C_AttributeError, "'", type_name(self), "' object has no such method");
#undef ARGS
}

/* ================================================================ modules */
static dict *g_modules;
static void mod_fn(dict *m, const char *name, int id) { dset_s(m, snew(name, slen(name)), vbi(id)); }

static val import_module(str *name) {
    val *c = dgets(g_modules, name);
    if (c) return *c;
    dict *m = dnew(); const char *n = name->s;
    if (seq(n, "math")) {
#define X(mod, fn) mod_fn(m, #fn, B_math_##fn);
        X(, sqrt) X(, sin) X(, cos) X(, tan) X(, asin) X(, acos) X(, atan) X(, atan2) X(, exp) X(, log) X(, log2) X(, log10) X(, floor)
        X(, ceil) X(, fabs) X(, pow) X(, fmod) X(, hypot) X(, degrees) X(, radians) X(, isnan) X(, isinf) X(, gcd) X(, trunc) X(, factorial) X(, isqrt) X(, isclose)
#undef X
        dset_s(m, snew("pi", 2), vflt(3.141592653589793)); dset_s(m, snew("e", 1), vflt(2.718281828459045));
        dset_s(m, snew("tau", 3), vflt(6.283185307179586)); dset_s(m, snew("inf", 3), vflt(1.0 / 0.0)); dset_s(m, snew("nan", 3), vflt(0.0 / 0.0));
    } else if (seq(n, "random")) {
        mod_fn(m, "seed", B_random_seed); mod_fn(m, "random", B_random_random); mod_fn(m, "randint", B_random_randint);
        mod_fn(m, "randrange", B_random_randrange); mod_fn(m, "choice", B_random_choice); mod_fn(m, "shuffle", B_random_shuffle); mod_fn(m, "uniform", B_random_uniform);
    } else if (seq(n, "time")) {
        mod_fn(m, "time", B_time_time); mod_fn(m, "sleep", B_time_sleep); mod_fn(m, "perf_counter", B_time_perf_counter); mod_fn(m, "monotonic", B_time_time);
    } else if (seq(n, "sys")) {
        mod_fn(m, "exit", B_sys_exit);
        dset_s(m, snew("argv", 4), vlist(lnew(2))); dset_s(m, snew("version", 7), vcs("MerdenPy 1.0 (Python 3 subset)"));
        dset_s(m, snew("platform", 8), vcs("merden")); dset_s(m, snew("maxsize", 7), vint(0x7FFFFFFFFFFFFFFFLL));
        dict *so = dnew(); mod_fn(so, "write", B_sysout_write); mod_fn(so, "flush", B_sysout_flush);
        dset_s(m, snew("stdout", 6), vp(T_MODULE, so)); dset_s(m, snew("stderr", 6), vp(T_MODULE, so));
    } else if (seq(n, "string")) {
        dset_s(m, snew("ascii_lowercase", 15), vcs("abcdefghijklmnopqrstuvwxyz")); dset_s(m, snew("ascii_uppercase", 15), vcs("ABCDEFGHIJKLMNOPQRSTUVWXYZ"));
        dset_s(m, snew("ascii_letters", 13), vcs("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ")); dset_s(m, snew("digits", 6), vcs("0123456789"));
        dset_s(m, snew("punctuation", 11), vcs("!\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~")); dset_s(m, snew("whitespace", 10), vcs(" \t\n\r\x0b\x0c"));
    } else return raise3(C_ModuleNotFoundError, "No module named '", n, "'");
    val mv = vp(T_MODULE, m);
    dset_s(g_modules, name, mv);
    return mv;
}

/* ================================================================ runtime init, errors, public API */
static void rt_init(void) {
    g_free_env = 0; g_ntb = 0; g_cur = 0; g_depth = 0; g_steps = 0; g_exit_code = 0; g_cur_exc = NONE_V; g_exc = NONE_V; g_echo = 0; on = 0; g_cap = 0;
    S_init = snew("__init__", 8); S_str = snew("__str__", 7); S_repr = snew("__repr__", 8); S_args = snew("args", 4); S_eq = snew("__eq__", 6);
    S_len = snew("__len__", 7); S_getitem = snew("__getitem__", 11); S_setitem = snew("__setitem__", 11); S_iter = snew("__iter__", 8);
    S_next = snew("__next__", 8); S_contains = snew("__contains__", 12); S_name = snew("__name__", 8); S_call = snew("__call__", 8);
    S_bool = snew("__bool__", 8); S_class = snew("__class__", 9);
    for (int i = 1; i <= 12; i++) { S_ops[i] = snew(op_dunder[i], slen(op_dunder[i])); S_rops[i] = snew(op_rdunder[i], slen(op_rdunder[i])); }
    g_builtins = dnew(); g_modules = dnew();
    C_object = cls_new("object", 0); dset_s(g_builtins, C_object->name, vp(T_CLASS, C_object));
    C_BaseException = mkexc("BaseException", C_object);
    { val ei = vbi(ID_EXC_INIT); dset_s(C_BaseException->attrs, S_init, ei); }
    C_Exception = mkexc("Exception", C_BaseException);
    C_ArithmeticError = mkexc("ArithmeticError", C_Exception); C_ZeroDivisionError = mkexc("ZeroDivisionError", C_ArithmeticError);
    C_OverflowError = mkexc("OverflowError", C_ArithmeticError); C_LookupError = mkexc("LookupError", C_Exception);
    C_IndexError = mkexc("IndexError", C_LookupError); C_KeyError = mkexc("KeyError", C_LookupError);
    C_ValueError = mkexc("ValueError", C_Exception); C_TypeError = mkexc("TypeError", C_Exception); C_NameError = mkexc("NameError", C_Exception);
    C_UnboundLocalError = mkexc("UnboundLocalError", C_NameError);
    C_AttributeError = mkexc("AttributeError", C_Exception); C_RuntimeError = mkexc("RuntimeError", C_Exception);
    C_RecursionError = mkexc("RecursionError", C_RuntimeError); C_NotImplementedError = mkexc("NotImplementedError", C_RuntimeError);
    C_StopIteration = mkexc("StopIteration", C_Exception); C_AssertionError = mkexc("AssertionError", C_Exception);
    C_ImportError = mkexc("ImportError", C_Exception); C_ModuleNotFoundError = mkexc("ModuleNotFoundError", C_ImportError);
    C_OSError = mkexc("OSError", C_Exception); C_MemoryError = mkexc("MemoryError", C_Exception); C_EOFError = mkexc("EOFError", C_Exception);
    C_SyntaxError = mkexc("SyntaxError", C_Exception);
    C_KeyboardInterrupt = mkexc("KeyboardInterrupt", C_BaseException); C_SystemExit = mkexc("SystemExit", C_BaseException);
    for (int i = 1; i < B_math_sqrt; i++) {      /* module functions live in their modules */
        dset_s(g_builtins, snew(builtin_names[i], slen(builtin_names[i])), vbi(i));
    }
    g_glob = env_new(0, 0, 1);
    dset_s(g_glob->vars, S_name, vcs("__main__"));
    if (!rng_state) rng_state = 1;
    rng_state ^= now_ms() * 2654435761u; if (!rng_state) rng_state = 88172645u;
}

static void print_error(void) {
    out_flush();
    if (g_ntb < MAX_TB) { g_tb[g_ntb].line = g_unw_line; g_tb[g_ntb].fn = 0; g_ntb++; }
    emits("Traceback (most recent call last):\n");
    for (int i = g_ntb - 1; i >= 0; i--) {
        char b[24]; fmt_i64(g_tb[i].line, b);
        emits("  File \""); emits(g_fname); emits("\", line "); emits(b); emits(", in ");
        emits(g_tb[i].fn ? g_tb[i].fn->s : "<module>"); emits("\n");
    }
    if (g_exc.t == T_INST) {
        cls *c = cls_of(g_exc);
        emits(c->name->s);
        sb_t sb = {0, 0, 0};
        if (c == C_KeyError || cls_sub(c, C_KeyError)) {
            val *a = dgets(((inst *)g_exc.p)->attrs, S_args);
            if (a && a->t == T_TUPLE && LST(*a)->n == 1) { sb_t *sv = g_cap; g_cap = &sb; write_val(LST(*a)->a[0], 1); g_cap = sv; }
            else exc_message(g_exc, &sb);
        } else exc_message(g_exc, &sb);
        if (sb.n) { emits(": "); emit(sb.p, sb.n); }
        emits("\n");
    }
    out_flush();
}

static void print_fatal(void) {
    out_flush();
    if (g_fatal == 2) {
        char b[24]; fmt_i64(g_synline, b);
        emits("  File \""); emits(g_fname); emits("\", line "); emits(b); emits("\n");
        emits(g_syntype); emits(": "); emits(g_synmsg); emits("\n");
    } else emits("MemoryError: out of memory (MerdenPy arena exhausted)\n");
    out_flush();
}

static int run_source(const char *src, int announce_syntax) {
    (void)announce_syntax;
    int n; char *code = prepare_source(src, &n);
    node *prog = parse_program(code, n);
    int r = exec_block(prog, g_glob);
    if (r == X_ERR) {
        if (g_exc.t == T_INST && cls_sub(cls_of(g_exc), C_SystemExit)) return -1;
        print_error(); return 1;
    }
    return 0;
}

static __attribute__((noinline)) size_t arena_alloc(void) {
    ar_chunks = 0; ar_total = 0; ar = 0; ar_n = ar_cap = 0;
    return chunk_new(0, 0) ? ar_cap : 0;
}

/* ---- run the interpreter on its own heap-allocated stack: Python recursion needs far more than the 128 KB kernel stack ---- */
#define PY_STACK_BYTES (3u * 1024u * 1024u)
static u8 *g_pystack;
static size_t g_pystack_n;

typedef void (*stk_fn)(void *);
static __attribute__((noinline)) void call_on_stack(void *top, stk_fn fn, void *arg) {
#if defined(__i386__)
    __asm__ volatile(
        "movl %%esp, %%esi\n\t"
        "movl %0, %%esp\n\t"
        "pushl %2\n\t"
        "call *%1\n\t"
        "movl %%esi, %%esp\n\t"
        : : "r"(top), "r"(fn), "r"(arg) : "esi", "eax", "ecx", "edx", "memory", "cc");
#elif defined(__x86_64__)
    __asm__ volatile(
        "movq %%rsp, %%r12\n\t"
        "movq %0, %%rsp\n\t"
        "movq %2, %%rdi\n\t"
        "call *%1\n\t"
        "movq %%r12, %%rsp\n\t"
        : : "r"(top), "r"(fn), "r"(arg) : "r12", "rax", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11", "memory", "cc");
#else
    fn(arg);
#endif
}

static void use_big_stack(void) {            /* sets g_stack_lim (and g_pystack when a big stack could be allocated) */
    char marker;
    g_pystack = (u8 *)kmalloc(PY_STACK_BYTES);
    g_pystack_n = PY_STACK_BYTES;
    if (!g_pystack) { g_pystack = (u8 *)kmalloc(1024u * 1024u); g_pystack_n = 1024u * 1024u; }
    if (g_pystack) g_stack_lim = (char *)g_pystack + 16 * 1024;
    else g_stack_lim = &marker - STACK_BUDGET;
}
static void run_on_stack(stk_fn fn, void *arg) {
    if (g_pystack) {
        uintptr_t top = ((uintptr_t)g_pystack + g_pystack_n - 64) & ~(uintptr_t)15;
        call_on_stack((void *)top, fn, arg);
    } else fn(arg);
}

typedef struct { const char *src; int rc; } runctx;
static void tramp_script(void *p) {
    runctx *c = (runctx *)p;
    rt_init();
    c->rc = run_source(c->src, 0);
}
static void tramp_snippet(void *p) {
    runctx *c = (runctx *)p;
    c->rc = run_source(c->src, 1);
}

int mpy_run(const char *source, const char *filename) {
    ar_cap = arena_alloc(); ar_n = 0;
    if (!ar_cap) { shell_print("python: not enough memory\n"); return 1; }
    use_big_stack();
    g_fname = filename ? filename : "<stdin>";
    runctx ctx = { source, 0 };
    int rc = 0;
    if (__builtin_setjmp(g_jb) == 0) {
        run_on_stack(tramp_script, &ctx);
        rc = ctx.rc;
        if (rc < 0) rc = g_exit_code;
    } else {
        print_fatal(); rc = 1;
    }
    out_flush();
    if (g_pystack) { kfree(g_pystack); g_pystack = 0; }
    arena_free();
    return rc;
}

static __attribute__((noinline)) int repl_exec(const char *snippet) {
    runctx ctx = { snippet, 0 };
    if (__builtin_setjmp(g_jb) == 0) run_on_stack(tramp_snippet, &ctx);
    else { print_fatal(); ctx.rc = g_fatal == 1 ? 2 : 1; }
    out_flush();
    return ctx.rc;
}

static void tramp_init(void *p) { (void)p; rt_init(); }

void mpy_repl(void) {
    ar_cap = arena_alloc(); ar_n = 0;
    if (!ar_cap) { shell_print("python: not enough memory\n"); return; }
    use_big_stack();
    g_fname = "<stdin>";
    if (__builtin_setjmp(g_jb) == 0) run_on_stack(tramp_init, 0);
    g_echo = 1;
    shell_print("MerdenPy 1.0 - Python 3 subset. Type exit() to leave.\n");
    for (;;) {
        char line[512];
        shell_print(">>> ");
        int r = merden_read_line(line, (int)sizeof line);
        if (r < 0) break;
        line[r < 511 ? r : 511] = 0;
        int blank = 1; for (int i = 0; line[i]; i++) if (!c_space((u8)line[i])) blank = 0;
        if (blank) continue;
        sb_t src = {0, 0, 0};
        sb_add(&src, line, slen(line)); sb_add(&src, "\n", 1);
        int need_more = 0; { int l = slen(line); while (l > 0 && c_space((u8)line[l - 1])) l--; if (l > 0 && line[l - 1] == ':') need_more = 1; }
        while (need_more) {
            shell_print("... ");
            int r2 = merden_read_line(line, (int)sizeof line);
            if (r2 < 0) break;
            line[r2 < 511 ? r2 : 511] = 0;
            int bl = 1; for (int i = 0; line[i]; i++) if (!c_space((u8)line[i])) bl = 0;
            if (bl) break;
            sb_add(&src, line, slen(line)); sb_add(&src, "\n", 1);
        }
        int rc = repl_exec(src.p);
        if (rc < 0) break;       /* exit() */
        if (rc == 2) { shell_print("(session memory is exhausted - leaving)\n"); break; }
    }
    out_flush();
    if (g_pystack) { kfree(g_pystack); g_pystack = 0; }
    arena_free();
}
