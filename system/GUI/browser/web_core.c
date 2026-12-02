#include "web.h"

int wa_init(warena *a, uint32_t cap) {
    a->base = (uint8_t *)web_raw_alloc(cap);
    a->cap = a->base ? cap : 0;
    a->used = 0;
    a->overflow = 0;
    return a->base != 0;
}

void wa_free(warena *a) {
    if (a->base) web_raw_free(a->base);
    a->base = 0; a->cap = a->used = 0;
}

void wa_reset(warena *a) { a->used = 0; a->overflow = 0; }

void *wa_alloc(warena *a, uint32_t n) {
    n = (n + 3u) & ~3u;
    if (!a->base || a->used + n > a->cap) { a->overflow = 1; return 0; }
    uint8_t *p = a->base + a->used;
    a->used += n;
    for (uint32_t i = 0; i < n; i++) p[i] = 0;
    return p;
}

char *wa_dup(warena *a, const char *s, int n) {
    if (n < 0) n = w_len(s);
    char *p = (char *)wa_alloc(a, (uint32_t)n + 1);
    if (!p) return 0;
    for (int i = 0; i < n; i++) p[i] = s[i];
    p[n] = 0;
    return p;
}

int w_len(const char *s) { int n = 0; while (s[n]) n++; return n; }
int w_eq(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }

int w_lc(int c) {
    c &= 0xFF;
    if (c >= 'A' && c <= 'Z') return c + 32;
    if (c >= 0xC0 && c <= 0xDF) return c + 32;
    switch (c) {
    case 0xA8: return 0xB8; case 0xAA: return 0xBA; case 0xAF: return 0xBF;
    case 0xB2: return 0xB3; case 0xA5: return 0xB4; case 0xA1: return 0xA2;
    }
    return c;
}

int w_uc(int c) {
    c &= 0xFF;
    if (c >= 'a' && c <= 'z') return c - 32;
    if (c >= 0xE0) return c - 32;
    switch (c) {
    case 0xB8: return 0xA8; case 0xBA: return 0xAA; case 0xBF: return 0xAF;
    case 0xB3: return 0xB2; case 0xB4: return 0xA5; case 0xA2: return 0xA1;
    }
    return c;
}

int w_ieq(const char *a, const char *b) {
    while (*a && w_lc(*a) == w_lc(*b)) { a++; b++; }
    return w_lc(*a) == w_lc(*b);
}
int w_neq(const char *a, const char *b, int n) {
    for (int i = 0; i < n; i++) if (a[i] != b[i] || !a[i]) return 0;
    return 1;
}
int w_nieq(const char *a, const char *b, int n) {
    for (int i = 0; i < n; i++) if (w_lc(a[i]) != w_lc(b[i]) || !a[i]) return 0;
    return 1;
}
int w_isspace(int c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }
int w_isdigit(int c) { return c >= '0' && c <= '9'; }
int w_isalpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

int w_find(const char *h, const char *nd) {
    int n = w_len(nd);
    if (!n) return 0;
    for (int i = 0; h[i]; i++) if (w_neq(h + i, nd, n)) return i;
    return -1;
}

int w_itoa(int32_t v, char *out) {
    char t[12]; int n = 0, k = 0;
    uint32_t u = v < 0 ? (uint32_t)(-(v + 1)) + 1u : (uint32_t)v;
    if (v < 0) out[k++] = '-';
    if (u == 0) t[n++] = '0';
    while (u) { t[n++] = (char)('0' + u % 10); u /= 10; }
    while (n) out[k++] = t[--n];
    out[k] = 0;
    return k;
}

int32_t w_atoi(const char *s, int *consumed) {
    int i = 0, neg = 0;
    while (w_isspace(s[i])) i++;
    if (s[i] == '-') { neg = 1; i++; } else if (s[i] == '+') i++;
    int st = i;
    int32_t v = 0;
    while (w_isdigit(s[i])) {
        if (v < 214748364) v = v * 10 + (s[i] - '0');
        i++;
    }
    if (consumed) *consumed = (i == st) ? 0 : i;
    return neg ? -v : v;
}

void w_scopy(char *dst, int sz, const char *src) {
    int i = 0;
    while (src[i] && i < sz - 1) { dst[i] = src[i]; i++; }
    dst[i] = 0;
}
void w_scat(char *dst, int sz, const char *src) {
    int l = w_len(dst);
    if (l < sz) w_scopy(dst + l, sz - l, src);
}

int web_cp_to_1251(uint32_t cp) {
    if (cp < 0x80) return (int)cp;
    if (cp >= 0x410 && cp <= 0x44F) return (int)(cp - 0x410 + 0xC0);
    switch (cp) {
    case 0x401: return 0xA8; case 0x451: return 0xB8;
    case 0x404: return 0xAA; case 0x454: return 0xBA;
    case 0x406: return 0xB2; case 0x456: return 0xB3;
    case 0x407: return 0xAF; case 0x457: return 0xBF;
    case 0x490: return 0xA5; case 0x491: return 0xB4;
    case 0x40E: return 0xA1; case 0x45E: return 0xA2;
    case 0xA0: return ' ';
    case 0xA7: return 0xA7; case 0xA9: return 0xA9; case 0xAB: return 0xAB; case 0xAE: return 0xAE;
    case 0xB0: return 0xB0; case 0xB1: return 0xB1; case 0xB5: return 0xB5; case 0xB6: return 0xB6;
    case 0xB7: return 0xB7; case 0xBB: return 0xBB;
    case 0x2013: return 0x96; case 0x2014: return 0x97;
    case 0x2018: return 0x91; case 0x2019: return 0x92;
    case 0x201C: return 0x93; case 0x201D: return 0x94;
    case 0x201E: return 0x84; case 0x2022: return 0x95; case 0x2026: return 0x85;
    case 0x20AC: return 0x88; case 0x2116: return 0xB9; case 0x2122: return 0x99;
    case 0x2190: return '<'; case 0x2192: return '>'; case 0x2191: return '^'; case 0x2193: return 'v';
    case 0x2212: return '-'; case 0xD7: return 'x'; case 0xF7: return '/';
    case 0xFEFF: return -2;
    }
    return -1;
}

int web_utf8_to_1251(const char *in, int n, char *out, int cap) {
    int o = 0, i = 0;
    while (i < n && o < cap - 1) {
        unsigned char c = (unsigned char)in[i];
        if (c < 0x80) { out[o++] = (char)c; i++; continue; }
        int len = 0; uint32_t cp = 0;
        if ((c & 0xE0) == 0xC0) { len = 2; cp = c & 0x1F; }
        else if ((c & 0xF0) == 0xE0) { len = 3; cp = c & 0x0F; }
        else if ((c & 0xF8) == 0xF0) { len = 4; cp = c & 0x07; }
        int ok = len && i + len <= n;
        for (int k = 1; ok && k < len; k++) {
            unsigned char d = (unsigned char)in[i + k];
            if ((d & 0xC0) != 0x80) ok = 0; else cp = (cp << 6) | (d & 0x3F);
        }
        if (!ok) { out[o++] = (char)c; i++; continue; }
        int r = web_cp_to_1251(cp);
        if (r == -2) { i += len; continue; }
        out[o++] = (char)(r < 0 ? '?' : r);
        i += len;
    }
    out[o] = 0;
    return o;
}

static const char *const tag_names[TAG_COUNT] = {
    "", "html", "head", "body", "title", "style", "script", "meta", "link",
    "div", "p", "span", "a", "br", "hr", "img", "pre",
    "ul", "ol", "li", "table", "thead", "tbody", "tfoot", "tr", "td", "th",
    "button", "input", "textarea", "form", "label", "select", "option",
    "h1", "h2", "h3", "h4", "h5", "h6",
    "b", "i", "u", "center", "font", "code"
};

int dom_tag_from_name(const char *name) {
    for (int i = 1; i < TAG_COUNT; i++) if (w_eq(name, tag_names[i])) return i;
    return TAG_OTHER;
}

wnode *dom_new_elem(wpage *pg, const char *name) {
    wnode *n = (wnode *)wa_alloc(&pg->doc, sizeof(wnode));
    if (!n) return 0;
    char lower[40]; int i = 0;
    while (name[i] && i < 39) { lower[i] = (char)w_lc(name[i]); i++; }
    lower[i] = 0;
    n->kind = 0;
    n->name = wa_dup(&pg->doc, lower, i);
    if (!n->name) return 0;
    n->tag = (uint8_t)dom_tag_from_name(lower);
    n->box_item = -1;
    return n;
}

wnode *dom_new_text(wpage *pg, const char *text) {
    wnode *n = (wnode *)wa_alloc(&pg->doc, sizeof(wnode));
    if (!n) return 0;
    n->kind = 1;
    n->text = wa_dup(&pg->doc, text, -1);
    if (!n->text) return 0;
    n->box_item = -1;
    return n;
}

void dom_remove(wnode *n) {
    if (!n || !n->parent) return;
    wnode *p = n->parent;
    if (n->prev) n->prev->next = n->next; else p->first = n->next;
    if (n->next) n->next->prev = n->prev; else p->last = n->prev;
    n->parent = n->prev = n->next = 0;
}

void dom_append(wnode *parent, wnode *c) {
    if (!parent || !c) return;
    dom_remove(c);
    c->parent = parent;
    c->prev = parent->last;
    c->next = 0;
    if (parent->last) parent->last->next = c; else parent->first = c;
    parent->last = c;
}

void dom_clear_children(wnode *n) {
    while (n->first) dom_remove(n->first);
}

const char *dom_attr(const wnode *n, const char *name) {
    for (wattr *a = n->attrs; a; a = a->next) if (w_eq(a->name, name)) return a->val;
    return 0;
}

char web_img_err[96];

void dom_set_attr(wpage *pg, wnode *n, const char *name, const char *val) {
    for (wattr *a = n->attrs; a; a = a->next)
        if (w_eq(a->name, name)) {
            char *v = wa_dup(&pg->doc, val, -1);
            if (v) a->val = v;
            return;
        }
    wattr *a = (wattr *)wa_alloc(&pg->doc, sizeof(wattr));
    if (!a) return;
    a->name = wa_dup(&pg->doc, name, -1);
    a->val = wa_dup(&pg->doc, val, -1);
    if (!a->name || !a->val) return;
    a->next = 0;
    wattr **pp = &n->attrs;
    while (*pp) pp = &(*pp)->next;
    *pp = a;
}

void dom_remove_attr(wnode *n, const char *name) {
    for (wattr **pp = &n->attrs; *pp; pp = &(*pp)->next)
        if (w_eq((*pp)->name, name)) { *pp = (*pp)->next; return; }
}

int dom_has_class(const wnode *n, const char *cls) {
    const char *c = dom_attr(n, "class");
    if (!c) return 0;
    int cl = w_len(cls);
    while (*c) {
        while (w_isspace(*c)) c++;
        int s = 0;
        while (c[s] && !w_isspace(c[s])) s++;
        if (s == cl && w_neq(c, cls, cl)) return 1;
        c += s;
    }
    return 0;
}

static void text_rec(const wnode *n, char *out, int cap, int *o) {
    for (const wnode *c = n->first; c; c = c->next) {
        if (c->kind == 1) {
            for (int i = 0; c->text[i] && *o < cap - 1; i++) out[(*o)++] = c->text[i];
        } else if (c->tag != TAG_SCRIPT && c->tag != TAG_STYLE) {
            text_rec(c, out, cap, o);
        }
    }
}

void dom_text_content(const wnode *n, char *out, int cap) {
    int o = 0;
    if (n->kind == 1) { w_scopy(out, cap, n->text); return; }
    text_rec(n, out, cap, &o);
    out[o] = 0;
}

wnode *dom_find_id(wnode *root, const char *id) {
    if (!root) return 0;
    for (wnode *c = root; c; ) {
        if (c->kind == 0) {
            const char *v = dom_attr(c, "id");
            if (v && w_eq(v, id)) return c;
        }
        if (c->first) c = c->first;
        else {
            while (c && c != root && !c->next) c = c->parent;
            if (!c || c == root) return 0;
            c = c->next;
        }
    }
    return 0;
}

static int is_void(const char *n) {
    static const char *const v[] = { "br", "hr", "img", "input", "meta", "link", "area", "base", "col", "embed", "source", "wbr", "track", 0 };
    for (int i = 0; v[i]; i++) if (w_eq(n, v[i])) return 1;
    return 0;
}

static void ser_rec(const wnode *n, char *out, int cap, int *o) {
#define PUT(ch) do { if (*o < cap - 1) out[(*o)++] = (ch); } while (0)
#define PUTS(s) do { const char *_s = (s); while (*_s) PUT(*_s++); } while (0)
    if (n->kind == 1) {
        for (int i = 0; n->text[i]; i++) {
            char c = n->text[i];
            if (c == '<') PUTS("&lt;"); else if (c == '>') PUTS("&gt;"); else if (c == '&') PUTS("&amp;"); else PUT(c);
        }
        return;
    }
    PUT('<'); PUTS(n->name);
    for (wattr *a = n->attrs; a; a = a->next) {
        PUT(' '); PUTS(a->name); PUTS("=\""); PUTS(a->val); PUT('"');
    }
    PUT('>');
    if (is_void(n->name)) return;
    for (const wnode *c = n->first; c; c = c->next) ser_rec(c, out, cap, o);
    PUTS("</"); PUTS(n->name); PUT('>');
#undef PUT
#undef PUTS
}

void dom_serialize(const wnode *n, char *out, int cap) {
    int o = 0;
    for (const wnode *c = n->first; c; c = c->next) ser_rec(c, out, cap, &o);
    out[o] = 0;
}

typedef struct { const char *n; int cp; } ent_t;
static const ent_t ents[] = {
    {"nbsp", 0xA0}, {"amp", '&'}, {"lt", '<'}, {"gt", '>'}, {"quot", '"'}, {"apos", '\''},
    {"copy", 0xA9}, {"reg", 0xAE}, {"mdash", 0x2014}, {"ndash", 0x2013}, {"hellip", 0x2026},
    {"laquo", 0xAB}, {"raquo", 0xBB}, {"bull", 0x2022}, {"middot", 0xB7}, {"times", 0xD7},
    {"divide", 0xF7}, {"deg", 0xB0}, {"plusmn", 0xB1}, {"euro", 0x20AC}, {"trade", 0x2122},
    {"rarr", 0x2192}, {"larr", 0x2190}, {"uarr", 0x2191}, {"darr", 0x2193}, {"sect", 0xA7},
    {"para", 0xB6}, {"lsquo", 0x2018}, {"rsquo", 0x2019}, {"ldquo", 0x201C}, {"rdquo", 0x201D},
    {"minus", 0x2212}, {"micro", 0xB5}, {"numero", 0x2116}, {0, 0}
};

static int decode_ents(const char *s, int n, char *out, int cap) {
    int o = 0;
    for (int i = 0; i < n && o < cap - 1; i++) {
        if (s[i] != '&') { out[o++] = s[i]; continue; }
        int j = i + 1, cp = -1;
        if (j < n && s[j] == '#') {
            j++;
            uint32_t v = 0; int hex = 0, any = 0;
            if (j < n && (s[j] == 'x' || s[j] == 'X')) { hex = 1; j++; }
            while (j < n) {
                int c = s[j], d;
                if (c >= '0' && c <= '9') d = c - '0';
                else if (hex && c >= 'a' && c <= 'f') d = c - 'a' + 10;
                else if (hex && c >= 'A' && c <= 'F') d = c - 'A' + 10;
                else break;
                v = v * (hex ? 16u : 10u) + (uint32_t)d;
                if (v > 0x10FFFF) v = 0x10FFFF;
                any = 1; j++;
            }
            if (any) cp = (int)v;
        } else {
            int k = j;
            while (k < n && k - j < 10 && w_isalpha(s[k])) k++;
            for (int e = 0; ents[e].n; e++) {
                int l = w_len(ents[e].n);
                if (l == k - j && w_neq(s + j, ents[e].n, l)) { cp = ents[e].cp; break; }
            }
            if (cp >= 0) j = k;
        }
        if (cp < 0) { out[o++] = '&'; continue; }
        if (j < n && s[j] == ';') j++;
        int r = web_cp_to_1251((uint32_t)cp);
        out[o++] = (char)(r < 0 ? '?' : r);
        i = j - 1;
    }
    out[o] = 0;
    return o;
}

#define STK_MAX 200

typedef struct {
    wpage  *pg;
    wnode  *stk[STK_MAX];
    int     sp;
} hp_t;

static int is_block_tag(const char *n) {
    static const char *const b[] = {
        "div", "p", "ul", "ol", "li", "h1", "h2", "h3", "h4", "h5", "h6", "table", "pre", "form",
        "hr", "blockquote", "section", "article", "header", "footer", "nav", "aside", "main",
        "fieldset", "figure", "dl", "dd", "dt", "address", "center", "details", "tr", "thead",
        "tbody", "tfoot", 0 };
    for (int i = 0; b[i]; i++) if (w_eq(n, b[i])) return 1;
    return 0;
}

static wnode *hp_top(hp_t *h) { return h->stk[h->sp - 1]; }

static void hp_pop_to(hp_t *h, int idx) { if (idx < 1) idx = 1; if (idx < h->sp) h->sp = idx; }

static int hp_find_open(hp_t *h, const char *name, const char *stop1, const char *stop2) {
    for (int i = h->sp - 1; i >= 1; i--) {
        const char *nm = h->stk[i]->name;
        if (w_eq(nm, name)) return i;
        if (stop1 && w_eq(nm, stop1)) return -1;
        if (stop2 && w_eq(nm, stop2)) return -1;
    }
    return -1;
}

static void hp_implied(hp_t *h, const char *t) {
    int i;
    wnode *top = hp_top(h);
    if (top->tag == TAG_HEAD) {
        if (!(w_eq(t, "title") || w_eq(t, "meta") || w_eq(t, "link") || w_eq(t, "style") ||
              w_eq(t, "script") || w_eq(t, "base") || w_eq(t, "noscript")))
            hp_pop_to(h, h->sp - 1);
    }
    if (w_eq(t, "body")) {
        i = hp_find_open(h, "head", 0, 0);
        if (i > 0) hp_pop_to(h, i);
    }
    if (w_eq(t, "li")) {
        i = hp_find_open(h, "li", "ul", "ol");
        if (i > 0) hp_pop_to(h, i);
    } else if (w_eq(t, "tr")) {
        i = hp_find_open(h, "tr", "table", 0);
        if (i > 0) hp_pop_to(h, i);
    } else if (w_eq(t, "td") || w_eq(t, "th")) {
        i = hp_find_open(h, "td", "tr", "table");
        int j = hp_find_open(h, "th", "tr", "table");
        if (j > i) i = j;
        if (i > 0) hp_pop_to(h, i);
    } else if (w_eq(t, "thead") || w_eq(t, "tbody") || w_eq(t, "tfoot")) {
        for (;;) {
            top = hp_top(h);
            if (top->tag == TAG_TR || top->tag == TAG_TD || top->tag == TAG_TH ||
                top->tag == TAG_THEAD || top->tag == TAG_TBODY || top->tag == TAG_TFOOT) hp_pop_to(h, h->sp - 1);
            else break;
        }
    } else if (w_eq(t, "option")) {
        i = hp_find_open(h, "option", "select", 0);
        if (i > 0) hp_pop_to(h, i);
    }
    top = hp_top(h);
    if (top->tag == TAG_P && (is_block_tag(t) || w_eq(t, "p"))) hp_pop_to(h, h->sp - 1);
}

static void hp_add_text(hp_t *h, const char *s, int n) {
    if (n <= 0) return;
    wpage *pg = h->pg;
    wnode *top = hp_top(h);
    char *tmp = (char *)wa_alloc(&pg->doc, (uint32_t)n + 1);
    if (!tmp) return;
    int m = decode_ents(s, n, tmp, n + 1);
    if (top->last && top->last->kind == 1) {
        int a = w_len(top->last->text);
        char *j = (char *)wa_alloc(&pg->doc, (uint32_t)(a + m + 1));
        if (!j) return;
        for (int i = 0; i < a; i++) j[i] = top->last->text[i];
        for (int i = 0; i < m; i++) j[a + i] = tmp[i];
        j[a + m] = 0;
        top->last->text = j;
        return;
    }
    wnode *t = dom_new_text(pg, tmp);
    if (t) dom_append(top, t);
}

static void hp_attr_add(hp_t *h, wnode *el, const char *name, int nl, const char *val, int vl) {
    wpage *pg = h->pg;
    char nm[40]; int i = 0;
    for (; i < nl && i < 39; i++) nm[i] = (char)w_lc(name[i]);
    nm[i] = 0;
    char *v = (char *)wa_alloc(&pg->doc, (uint32_t)vl + 1);
    if (!v) return;
    decode_ents(val, vl, v, vl + 1);
    wattr *a = (wattr *)wa_alloc(&pg->doc, sizeof(wattr));
    if (!a) return;
    a->name = wa_dup(&pg->doc, nm, -1);
    a->val = v;
    wattr **pp = &el->attrs;
    while (*pp) { if (w_eq((*pp)->name, nm)) return; pp = &(*pp)->next; }
    *pp = a;
}

static void hp_parse(hp_t *h, const char *src, int n) {
    wpage *pg = h->pg;
    int p = 0;
    while (p < n) {
        if (src[p] != '<') {
            int q = p;
            while (q < n && src[q] != '<') q++;
            hp_add_text(h, src + p, q - p);
            p = q;
            continue;
        }
        if (p + 3 < n && src[p + 1] == '!' && src[p + 2] == '-' && src[p + 3] == '-') {
            int q = p + 4;
            while (q + 2 < n && !(src[q] == '-' && src[q + 1] == '-' && src[q + 2] == '>')) q++;
            p = q + 3 > n ? n : q + 3;
            continue;
        }
        if (p + 1 < n && (src[p + 1] == '!' || src[p + 1] == '?')) {
            while (p < n && src[p] != '>') p++;
            p++;
            continue;
        }
        if (p + 1 < n && src[p + 1] == '/' && p + 2 < n && w_isalpha(src[p + 2])) {
            int q = p + 2, s = q;
            while (q < n && src[q] != '>' && !w_isspace(src[q])) q++;
            char nm[40]; int l = q - s; if (l > 39) l = 39;
            for (int i = 0; i < l; i++) nm[i] = (char)w_lc(src[s + i]);
            nm[l] = 0;
            while (q < n && src[q] != '>') q++;
            p = q + 1;
            if (w_eq(nm, "body") || w_eq(nm, "html")) continue;
            int i = hp_find_open(h, nm, 0, 0);
            if (i > 0) hp_pop_to(h, i);
            continue;
        }
        if (p + 1 < n && w_isalpha(src[p + 1])) {
            int q = p + 1, s = q;
            while (q < n && !w_isspace(src[q]) && src[q] != '>' && src[q] != '/') q++;
            char nm[40]; int l = q - s; if (l > 39) l = 39;
            for (int i = 0; i < l; i++) nm[i] = (char)w_lc(src[s + i]);
            nm[l] = 0;
            hp_implied(h, nm);
            wnode *el = dom_new_elem(pg, nm);
            if (!el) return;
            int selfclose = 0;
            for (;;) {
                while (q < n && (w_isspace(src[q]))) q++;
                if (q >= n) break;
                if (src[q] == '>') { q++; break; }
                if (src[q] == '/') { selfclose = 1; q++; continue; }
                int as = q;
                while (q < n && !w_isspace(src[q]) && src[q] != '=' && src[q] != '>' && src[q] != '/') q++;
                int al = q - as;
                while (q < n && w_isspace(src[q])) q++;
                const char *vp = ""; int vl = 0;
                if (q < n && src[q] == '=') {
                    q++;
                    while (q < n && w_isspace(src[q])) q++;
                    if (q < n && (src[q] == '"' || src[q] == '\'')) {
                        char qc = src[q++];
                        int vs = q;
                        while (q < n && src[q] != qc) q++;
                        vp = src + vs; vl = q - vs;
                        if (q < n) q++;
                    } else {
                        int vs = q;
                        while (q < n && !w_isspace(src[q]) && src[q] != '>') q++;
                        vp = src + vs; vl = q - vs;
                    }
                }
                if (al > 0) hp_attr_add(h, el, src + as, al, vp, vl);
            }
            p = q;
            dom_append(hp_top(h), el);
            if (is_void(nm) || selfclose) continue;
            if (w_eq(nm, "script") || w_eq(nm, "style") || w_eq(nm, "textarea") || w_eq(nm, "title")) {
                int cs = p, ce = p;
                int nl = l;
                while (ce < n) {
                    if (src[ce] == '<' && ce + 1 < n && src[ce + 1] == '/' &&
                        w_nieq(src + ce + 2, nm, nl)) break;
                    ce++;
                }
                if (ce > cs) {
                    int raw = w_eq(nm, "script") || w_eq(nm, "style");
                    char *t = (char *)wa_alloc(&pg->doc, (uint32_t)(ce - cs) + 1);
                    if (t) {
                        if (raw) { for (int i = 0; i < ce - cs; i++) t[i] = src[cs + i]; t[ce - cs] = 0; }
                        else decode_ents(src + cs, ce - cs, t, ce - cs + 1);
                        wnode *tn = dom_new_text(pg, t);
                        if (tn) dom_append(el, tn);
                    }
                }
                while (ce < n && src[ce] != '>') ce++;
                p = ce + 1;
                continue;
            }
            if (h->sp < STK_MAX) h->stk[h->sp++] = el;
            continue;
        }
        hp_add_text(h, "<", 1);
        p++;
    }
}

static wnode *find_child(wnode *p, int tag) {
    for (wnode *c = p->first; c; c = c->next) if (c->kind == 0 && c->tag == tag) return c;
    return 0;
}

#define DOM_RESERVE 16384u      /* запас арени для html/head/body, коли сторінка забила арену повністю */

static void fix_structure(wpage *pg) {
    pg->doc.cap += DOM_RESERVE;      /* wa_init виділяє cap + DOM_RESERVE, тож тут це безпечно */
    wnode *root = pg->root;
    wnode *html = find_child(root, TAG_HTML);
    if (!html) {
        html = dom_new_elem(pg, "html");
        if (!html) { pg->doc.cap -= DOM_RESERVE; return; }
        while (root->first) dom_append(html, root->first);
        dom_append(root, html);
    } else {
        for (wnode *c = root->first, *nx; c; c = nx) {
            nx = c->next;
            if (c != html) dom_append(html, c);
        }
    }
    wnode *head = find_child(html, TAG_HEAD);
    if (!head) {
        head = dom_new_elem(pg, "head");
        if (!head) { pg->doc.cap -= DOM_RESERVE; return; }
        head->parent = html;
        head->next = html->first;
        if (html->first) html->first->prev = head; else html->last = head;
        html->first = head;
    }
    wnode *body = find_child(html, TAG_BODY);
    if (!body) {
        body = dom_new_elem(pg, "body");
        if (!body) { pg->doc.cap -= DOM_RESERVE; return; }
        for (wnode *c = html->first, *nx; c; c = nx) {
            nx = c->next;
            if (c != head) dom_append(body, c);
        }
        dom_append(html, body);
    } else {
        for (wnode *c = html->first, *nx; c; c = nx) {
            nx = c->next;
            if (c != head && c != body) dom_append(body, c);
        }
    }
    pg->html = html; pg->head = head; pg->body = body;
    pg->doc.cap -= DOM_RESERVE;
}

int html_parse(wpage *pg, const char *src, int len) {
    int need = len + 1;
    char *buf = (char *)web_raw_alloc((uint32_t)need);
    if (!buf) return -1;
    int bom = (len >= 3 && (uint8_t)src[0] == 0xEF && (uint8_t)src[1] == 0xBB && (uint8_t)src[2] == 0xBF) ? 3 : 0;
    int is1251 = 0;
    {
        int lim = len < 1500 ? len : 1500;
        for (int i = 0; i + 12 < lim; i++)
            if (src[i] == 'c' || src[i] == 'C')
                if (w_nieq(src + i, "charset=windows-1251", 20) || w_nieq(src + i, "charset=\"windows-1251", 21) ||
                    w_nieq(src + i, "charset=cp1251", 14)) { is1251 = 1; break; }
    }
    int n;
    if (is1251) { n = len - bom; for (int i = 0; i < n; i++) buf[i] = src[bom + i]; buf[n] = 0; }
    else n = web_utf8_to_1251(src + bom, len - bom, buf, need);

    pg->root = dom_new_elem(pg, "#root");
    if (!pg->root) { web_raw_free(buf); return -1; }
    hp_t *h = (hp_t *)web_raw_alloc(sizeof(hp_t));
    if (!h) { web_raw_free(buf); return -1; }
    h->pg = pg; h->sp = 1; h->stk[0] = pg->root;
    hp_parse(h, buf, n);
    web_raw_free(h);
    web_raw_free(buf);
    fix_structure(pg);

    pg->title = 0;
    wnode *t = 0;
    for (wnode *c = pg->head->first; c; c = c->next) if (c->tag == TAG_TITLE) { t = c; break; }
    if (t) {
        char tmp[128];
        dom_text_content(t, tmp, sizeof tmp);
        int a = 0, b = w_len(tmp);
        while (a < b && w_isspace(tmp[a])) a++;
        while (b > a && w_isspace(tmp[b - 1])) b--;
        pg->title = wa_dup(&pg->doc, tmp + a, b - a);
    }
    return 0;
}

void html_parse_fragment(wpage *pg, wnode *parent, const char *src) {
    int len = w_len(src);
    hp_t *h = (hp_t *)web_raw_alloc(sizeof(hp_t));
    if (!h) return;
    h->pg = pg; h->sp = 1; h->stk[0] = parent;
    hp_parse(h, src, len);
    web_raw_free(h);
}

static int url_scheme_len(const char *u) {
    int i = 0;
    while (u[i] && (w_isalpha(u[i]) || w_isdigit(u[i]) || u[i] == '+' || u[i] == '-' || u[i] == '.')) i++;
    return (u[i] == ':' && i >= 2) ? i : 0;
}

void web_resolve_url(const char *base, const char *rel, char *out, int sz) {
    out[0] = 0;
    if (!rel || !rel[0]) { w_scopy(out, sz, base); return; }
    if (url_scheme_len(rel)) { w_scopy(out, sz, rel); return; }

    char b[768]; w_scopy(b, sizeof b, base);
    { int q = 0; while (b[q] && b[q] != '#') q++; b[q] = 0; }
    if (rel[0] == '#') { w_scopy(out, sz, b); w_scat(out, sz, rel); return; }

    char prefix[160]; prefix[0] = 0;
    int pl = 0;
    int sl = url_scheme_len(b);
    if (sl) {
        pl = sl + 1;
        if (b[pl] == '/' && b[pl + 1] == '/') {
            pl += 2;
            while (b[pl] && b[pl] != '/') pl++;
        }
    }
    if (pl > 159) pl = 159;
    for (int i = 0; i < pl; i++) prefix[i] = b[i];
    prefix[pl] = 0;
    const char *path = b + pl;
    int has_auth = sl && b[sl + 1] == '/' && b[sl + 2] == '/';

    if (rel[0] == '/' && rel[1] == '/') {
        char t[768]; w_scopy(t, sizeof t, b); t[sl + 1] = 0;
        w_scopy(out, sz, t); w_scat(out, sz, rel);
        return;
    }

    char joined[768]; joined[0] = 0;
    if (rel[0] == '/') {
        w_scopy(joined, sizeof joined, rel);
    } else {
        int l = w_len(path), k = l;
        while (k > 0 && path[k - 1] != '/') k--;
        int i = 0;
        for (; i < k && i < 760; i++) joined[i] = path[i];
        joined[i] = 0;
        if (!has_auth && k == 0 && sl && !(path[0] == '/')) {  }
        w_scat(joined, sizeof joined, rel);
    }
    char tail[512]; tail[0] = 0;
    for (int i = 0; joined[i]; i++)
        if (joined[i] == '?' || joined[i] == '#') { w_scopy(tail, sizeof tail, joined + i); joined[i] = 0; break; }
    char res[768]; int ro = 0;
    int abs = joined[0] == '/';
    int i = 0;
    if (abs) res[ro++] = '/';
    int segstart_stack[40]; int sd = 0;
    while (joined[i]) {
        int s = i;
        while (joined[i] && joined[i] != '/') i++;
        int sl2 = i - s;
        if (sl2 == 0 || (sl2 == 1 && joined[s] == '.')) {  }
        else if (sl2 == 2 && joined[s] == '.' && joined[s + 1] == '.') {
            if (sd > 0) ro = segstart_stack[--sd];
        } else {
            if (sd < 40) segstart_stack[sd++] = ro;
            for (int k = 0; k < sl2 && ro < 760; k++) res[ro++] = joined[s + k];
            if (joined[i] == '/' && ro < 760) res[ro++] = '/';
        }
        if (joined[i] == '/') i++;
    }
    res[ro] = 0;
    w_scopy(out, sz, prefix);
    w_scat(out, sz, res);
    w_scat(out, sz, tail);
}