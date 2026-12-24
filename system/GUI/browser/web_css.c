
#include "web.h"

enum {
    P_NONE = 0, P_COLOR, P_BG, P_BGCOLOR, P_FONT_SIZE, P_FONT_WEIGHT, P_FONT_STYLE, P_FONT,
    P_TEXT_DECO, P_TEXT_ALIGN, P_DISPLAY,
    P_MARGIN, P_MARGIN_T, P_MARGIN_R, P_MARGIN_B, P_MARGIN_L,
    P_PADDING, P_PADDING_T, P_PADDING_R, P_PADDING_B, P_PADDING_L,
    P_BORDER, P_BORDER_T, P_BORDER_R, P_BORDER_B, P_BORDER_L,
    P_BORDER_COLOR, P_BORDER_WIDTH, P_BORDER_STYLE,
    P_WIDTH, P_HEIGHT, P_MAXW, P_MINW, P_MINH,
    P_LINE_H, P_WS, P_LIST, P_LIST_TYPE, P_BOXSIZING, P_RADIUS,
    P_FLEX_DIR, P_JUSTIFY, P_ALIGN_ITEMS, P_FLEX_WRAP, P_FLEX_FLOW, P_GAP, P_FLEX, P_FLEX_GROW,
    P_GRID_COLS, P_VISIBILITY, P_TEXT_TRANSFORM, P_FLOAT, P_COLLAPSE,
    P_BGIMAGE, P_OPACITY, P_BOXSHADOW,
    P_POSITION, P_TOP, P_RIGHT, P_BOTTOM, P_LEFT,
    P_ROW_GAP, P_COL_GAP, P_FLEX_BASIS, P_FLEX_SHRINK,
    P_MARGIN_INLINE, P_JUSTIFY_ITEMS, P_PLACE_ITEMS,
    P_COUNT
};

typedef struct { const char *n; int id; } pname_t;
static const pname_t pnames[] = {
    {"color", P_COLOR}, {"background", P_BG}, {"background-color", P_BGCOLOR},
    {"font-size", P_FONT_SIZE}, {"font-weight", P_FONT_WEIGHT}, {"font-style", P_FONT_STYLE}, {"font", P_FONT},
    {"text-decoration", P_TEXT_DECO}, {"text-decoration-line", P_TEXT_DECO}, {"text-align", P_TEXT_ALIGN},
    {"display", P_DISPLAY},
    {"margin", P_MARGIN}, {"margin-inline", P_MARGIN_INLINE}, {"margin-inline-start", P_MARGIN_L}, {"margin-inline-end", P_MARGIN_R}, {"margin-block-start", P_MARGIN_T}, {"margin-block-end", P_MARGIN_B}, {"margin-top", P_MARGIN_T}, {"margin-right", P_MARGIN_R},
    {"margin-bottom", P_MARGIN_B}, {"margin-left", P_MARGIN_L},
    {"padding", P_PADDING}, {"padding-top", P_PADDING_T}, {"padding-right", P_PADDING_R},
    {"padding-bottom", P_PADDING_B}, {"padding-left", P_PADDING_L},
    {"border", P_BORDER}, {"border-top", P_BORDER_T}, {"border-right", P_BORDER_R},
    {"border-bottom", P_BORDER_B}, {"border-left", P_BORDER_L},
    {"border-color", P_BORDER_COLOR}, {"border-width", P_BORDER_WIDTH}, {"border-style", P_BORDER_STYLE},
    {"width", P_WIDTH}, {"height", P_HEIGHT}, {"max-width", P_MAXW}, {"min-width", P_MINW},
    {"min-height", P_MINH}, {"line-height", P_LINE_H}, {"white-space", P_WS},
    {"list-style", P_LIST}, {"list-style-type", P_LIST_TYPE}, {"box-sizing", P_BOXSIZING},
    {"border-radius", P_RADIUS}, {"flex-direction", P_FLEX_DIR}, {"justify-content", P_JUSTIFY},
    {"align-items", P_ALIGN_ITEMS}, {"justify-items", P_JUSTIFY_ITEMS}, {"place-items", P_PLACE_ITEMS}, {"flex-wrap", P_FLEX_WRAP}, {"flex-flow", P_FLEX_FLOW},
    {"gap", P_GAP}, {"grid-gap", P_GAP}, {"column-gap", P_COL_GAP}, {"row-gap", P_ROW_GAP}, {"flex-basis", P_FLEX_BASIS}, {"flex-shrink", P_FLEX_SHRINK}, {"flex", P_FLEX}, {"flex-grow", P_FLEX_GROW},
    {"grid-template-columns", P_GRID_COLS}, {"visibility", P_VISIBILITY},
    {"text-transform", P_TEXT_TRANSFORM}, {"float", P_FLOAT}, {"border-collapse", P_COLLAPSE},
    {"background-image", P_BGIMAGE}, {"opacity", P_OPACITY}, {"box-shadow", P_BOXSHADOW},
    {"position", P_POSITION}, {"top", P_TOP}, {"right", P_RIGHT}, {"bottom", P_BOTTOM}, {"left", P_LEFT},
    {0, 0}
};

typedef struct cssvar { const char *name; char *val; struct cssvar *next; } cssvar;

static void trim_range(const char *s, int *a, int *b) {
    while (*a < *b && w_isspace(s[*a])) (*a)++;
    while (*b > *a && w_isspace(s[*b - 1])) (*b)--;
}

static const char *next_tok(const char *p, char *out, int cap) {
    while (*p && w_isspace(*p)) p++;
    if (!*p) { out[0] = 0; return p; }
    int o = 0, depth = 0; char q = 0;
    while (*p) {
        char c = *p;
        if (q) { if (c == q) q = 0; }
        else if (c == '"' || c == '\'') q = c;
        else if (c == '(') depth++;
        else if (c == ')') { if (depth) depth--; }
        else if (w_isspace(c) && !depth) break;
        if (o < cap - 1) out[o++] = c;
        p++;
    }
    out[o] = 0;
    return p;
}

static int parse_num100(const char *s, int *consumed, int *out) {
    int i = 0, neg = 0, v = 0, any = 0;
    if (s[i] == '-') { neg = 1; i++; } else if (s[i] == '+') i++;
    while (w_isdigit(s[i])) { if (v < 100000) { v = v * 10 + (s[i] - '0'); if (v > 100000) v = 100000; } any = 1; i++; }
    v *= 100;
    if (s[i] == '.') {
        i++;
        int mul = 10;
        while (w_isdigit(s[i])) { if (mul) { v += (s[i] - '0') * mul; mul /= 10; } any = 1; i++; }
    }
    if (!any) return 0;
    *consumed = i;
    *out = neg ? -v : v;
    return 1;
}

static int g_vw = 800, g_vh = 600;

enum { L_FAIL = 0, L_PX = 1, L_PCT = 2, L_AUTO = 3, L_NUM = 4 };

static int parse_len_atom(const char *s, int base_px, int vw, int *out) {
    if (w_eq(s, "auto")) return L_AUTO;
    int used, n;
    if (!parse_num100(s, &used, &n)) return L_FAIL;
    const char *u = s + used;
    if (!*u) { *out = n / 100; return n == 0 ? L_PX : L_NUM; }
    if (w_ieq(u, "px")) { *out = n / 100; return L_PX; }
    if (w_ieq(u, "em")) { *out = (int)(((int64_t)n * base_px) / 100); return L_PX; }
    if (w_ieq(u, "rem")) { *out = (n * 16) / 100; return L_PX; }
    if (w_ieq(u, "ex") || w_ieq(u, "ch")) { *out = ((int64_t)n * base_px) / 200; return L_PX; }
    if (w_ieq(u, "pt")) { *out = (n * 4) / 300; return L_PX; }
    if (w_ieq(u, "pc")) { *out = (n * 16) / 100; return L_PX; }
    if (w_ieq(u, "cm")) { *out = (n * 38) / 100; return L_PX; }
    if (w_ieq(u, "mm")) { *out = (n * 38) / 1000; return L_PX; }
    if (w_ieq(u, "in")) { *out = (n * 96) / 100; return L_PX; }
    if (w_ieq(u, "%")) { *out = n / 100; return L_PCT; }
    if (w_ieq(u, "vw")) { *out = (int)((int64_t)n * vw / 10000); return L_PX; }
    if ((w_ieq(u, "vh") || w_ieq(u, "dvh") || w_ieq(u, "svh") || w_ieq(u, "lvh"))) { *out = (int)((int64_t)n * g_vh / 10000); return L_PX; }
    if (w_ieq(u, "vmin") || w_ieq(u, "vmax")) { int v = w_ieq(u, "vmin") ? (vw < g_vh ? vw : g_vh) : (vw > g_vh ? vw : g_vh); *out = (int)((int64_t)n * v / 10000); return L_PX; }
    return L_FAIL;
}

/* Bounded CSS math: same-dimension additions/subtractions, min/max/clamp.
   Mixed percentages and lengths require a containing-block expression tree,
   so they are deliberately not evaluated as viewport percentages. */
static int len_math(const char *s,int base,int vw,int *out,int level) {
    if(level>8) return L_FAIL;
    int n=w_len(s), a=0,b=n; trim_range(s,&a,&b); s+=a;n=b-a;
    char buf[200]; if(n<1 || n>=(int)sizeof buf) return L_FAIL;
    for(int i=0;i<n;i++) buf[i]=s[i];buf[n]=0;s=buf;
    int mode=0,start=0;
    if(w_nieq(s,"calc(",5)){mode=1;start=5;}
    else if(w_nieq(s,"min(",4)){mode=2;start=4;}
    else if(w_nieq(s,"max(",4)){mode=3;start=4;}
    else if(w_nieq(s,"clamp(",6)){mode=4;start=6;}
    if(!mode) { int r=parse_len_atom(s,base,vw,out); if(r==L_PX || r==L_NUM || r==L_PCT) { if(*out>32767)*out=32767; if(*out< -32767)*out=-32767; } return r; }
    if(s[n-1]!=')') return L_FAIL;
    int values[20], count=0, kind=0, depth=0, sign=1; a=start;
    for(int i=start;i<n;i++){
        char c=s[i];
        if(c=='(')depth++; else if(c==')')depth--;
        int split=i==n-1 || (depth==0 && ((mode==1 && (c=='+' || c=='-') && i>a && w_isspace(s[i-1]) && w_isspace(s[i+1])) || (mode!=1 && c==',')));
        if(!split)continue;
        char chunk[200];int l=i-a;
        if(l<1 || l>=(int)sizeof chunk || count>=20)return L_FAIL;
        for(int j=0;j<l;j++)chunk[j]=s[a+j];chunk[l]=0;
        int v,k=len_math(chunk,base,vw,&v,level+1);
        if(k!=L_PX && k!=L_PCT)return L_FAIL;
        if(kind && kind!=k)return L_FAIL;kind=k;
        values[count++]=mode==1?sign*v:v;
        sign=c=='-'?-1:1;a=i+1;
    }
    if(!count || (mode==4 && count!=3))return L_FAIL;
    int r=values[0];
    if(mode==1)for(int i=1;i<count;i++)r+=values[i];
    if(mode==2)for(int i=1;i<count;i++)if(values[i]<r)r=values[i];
    if(mode==3)for(int i=1;i<count;i++)if(values[i]>r)r=values[i];
    if(mode==4)r=values[1]<values[2]?values[1]:values[2],r=r>values[0]?r:values[0];
    *out=r>32767?32767:r< -32767?-32767:r;
    return kind;
}
static int parse_len(const char*s,int base,int vw,int*out){return len_math(s,base,vw,out,0);}

typedef struct { const char *n; int32_t c; } ncolor_t;
static const ncolor_t named[] = {
    {"black", 0x000000}, {"white", 0xFFFFFF}, {"red", 0xFF0000}, {"green", 0x008000}, {"blue", 0x0000FF},
    {"yellow", 0xFFFF00}, {"orange", 0xFFA500}, {"purple", 0x800080}, {"gray", 0x808080}, {"grey", 0x808080},
    {"silver", 0xC0C0C0}, {"maroon", 0x800000}, {"navy", 0x000080}, {"teal", 0x008080}, {"lime", 0x00FF00},
    {"aqua", 0x00FFFF}, {"cyan", 0x00FFFF}, {"fuchsia", 0xFF00FF}, {"magenta", 0xFF00FF}, {"olive", 0x808000},
    {"pink", 0xFFC0CB}, {"brown", 0xA52A2A}, {"gold", 0xFFD700}, {"indigo", 0x4B0082}, {"violet", 0xEE82EE},
    {"lightgray", 0xD3D3D3}, {"lightgrey", 0xD3D3D3}, {"darkgray", 0xA9A9A9}, {"darkgrey", 0xA9A9A9},
    {"dimgray", 0x696969}, {"lightblue", 0xADD8E6}, {"lightgreen", 0x90EE90}, {"darkblue", 0x00008B},
    {"darkgreen", 0x006400}, {"darkred", 0x8B0000}, {"crimson", 0xDC143C}, {"coral", 0xFF7F50},
    {"tomato", 0xFF6347}, {"salmon", 0xFA8072}, {"khaki", 0xF0E68C}, {"beige", 0xF5F5DC}, {"ivory", 0xFFFFF0},
    {"lavender", 0xE6E6FA}, {"whitesmoke", 0xF5F5F5}, {"gainsboro", 0xDCDCDC}, {"steelblue", 0x4682B4},
    {"royalblue", 0x4169E1}, {"skyblue", 0x87CEEB}, {"dodgerblue", 0x1E90FF}, {"slategray", 0x708090},
    {"slategrey", 0x708090}, {"orangered", 0xFF4500}, {"firebrick", 0xB22222}, {"seagreen", 0x2E8B57},
    {"forestgreen", 0x228B22}, {"limegreen", 0x32CD32}, {"turquoise", 0x40E0D0}, {"chocolate", 0xD2691E},
    {"tan", 0xD2B48C}, {"wheat", 0xF5DEB3}, {"snow", 0xFFFAFA}, {"azure", 0xF0FFFF}, {"aliceblue", 0xF0F8FF},
    {"midnightblue", 0x191970}, {"darkorange", 0xFF8C00}, {"hotpink", 0xFF69B4}, {"deeppink", 0xFF1493},
    {"mediumpurple", 0x9370DB}, {"rebeccapurple", 0x663399}, {"darkslategray", 0x2F4F4F}, {"cornflowerblue", 0x6495ED},
    {0, 0}
};

static int hexv(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int g_alpha = 255;
static int32_t g_cur_backdrop = 0xFFFFFF;

static int iabs_(int v) { return v < 0 ? -v : v; }

static int32_t mix_rgb(int32_t base, int32_t c, int a) {
    if (a >= 255) return c;
    if (a <= 0) return base;
    int r = ((((base >> 16) & 255) * (255 - a)) + (((c >> 16) & 255) * a) + 127) / 255;
    int g = ((((base >> 8) & 255) * (255 - a)) + (((c >> 8) & 255) * a) + 127) / 255;
    int b = (((base & 255) * (255 - a)) + ((c & 255) * a) + 127) / 255;
    return (r << 16) | (g << 8) | b;
}

static int32_t col_alpha(int32_t c) {
    if (c < 0 || g_alpha >= 255) return c;
    return mix_rgb(g_cur_backdrop, c, g_alpha);
}

static void hsl_to_rgb(int h, int s, int l, int *r, int *g, int *b) {
    int c = ((1000 - iabs_(2 * l - 1000)) * s) / 1000;
    int h6 = (h * 1000) / 60;
    int hm = h6 % 2000;
    int x = (c * (1000 - iabs_(hm - 1000))) / 1000;
    int m = l - c / 2;
    int r1 = 0, g1 = 0, b1 = 0;
    switch (h6 / 1000) {
    case 0: r1 = c; g1 = x; break;
    case 1: r1 = x; g1 = c; break;
    case 2: g1 = c; b1 = x; break;
    case 3: g1 = x; b1 = c; break;
    case 4: r1 = x; b1 = c; break;
    default: r1 = c; b1 = x; break;
    }
    *r = ((r1 + m) * 255 + 500) / 1000; *g = ((g1 + m) * 255 + 500) / 1000; *b = ((b1 + m) * 255 + 500) / 1000;
    if (*r < 0) *r = 0; if (*r > 255) *r = 255;
    if (*g < 0) *g = 0; if (*g > 255) *g = 255;
    if (*b < 0) *b = 0; if (*b > 255) *b = 255;
}

int css_parse_color(const char *s, int32_t *out) {
    g_alpha = 255;
    while (w_isspace(*s)) s++;
    if (s[0] == '#') {
        int n = 0; while (hexv(s[1 + n]) >= 0) n++;
        if (n == 3 || n == 4) {
            int r = hexv(s[1]), g = hexv(s[2]), b = hexv(s[3]);
            *out = (r * 17 << 16) | (g * 17 << 8) | (b * 17);
            if (n == 4) { g_alpha = hexv(s[4]) * 17; if (g_alpha < 8) *out = -1; }
            return 1;
        }
        if (n == 6 || n == 8) {
            int v = 0;
            for (int i = 0; i < 6; i++) v = (v << 4) | hexv(s[1 + i]);
            *out = v;
            if (n == 8) { g_alpha = (hexv(s[7]) << 4) | hexv(s[8]); if (g_alpha < 8) *out = -1; }
            return 1;
        }
        return 0;
    }
    if (w_nieq(s, "rgb", 3)) {
        const char *p = s + 3;
        if (*p == 'a' || *p == 'A') p++;
        if (*p != '(') return 0;
        p++;
        int v[4] = {0, 0, 0, 255}; int k = 0;
        while (*p && *p != ')' && k < 4) {
            while (w_isspace(*p) || *p == ',' || *p == '/') p++;
            int used, n;
            if (!parse_num100(p, &used, &n)) break;
            p += used;
            int x = n / 100;
            if (*p == '%') { p++; x = k < 3 ? (n * 255) / 10000 : (n * 255) / 10000; }
            else if (k == 3) x = n >= 100 ? 255 : (n * 255) / 100;
            if (x < 0) x = 0; if (x > 255) x = 255;
            v[k++] = x;
        }
        if (k < 3) return 0;
        g_alpha = v[3];
        *out = (v[3] < 8) ? -1 : (v[0] << 16) | (v[1] << 8) | v[2];
        return 1;
    }
    if (w_nieq(s, "hsl", 3)) {
        const char *p = s + 3;
        if (*p == 'a' || *p == 'A') p++;
        if (*p != '(') return 0;
        p++;
        int v[4] = {0, 0, 0, 100}; int k = 0;
        while (*p && *p != ')' && k < 4) {
            while (w_isspace(*p) || *p == ',' || *p == '/') p++;
            int used, n;
            if (!parse_num100(p, &used, &n)) break;
            p += used;
            if (k == 0 && (w_nieq(p, "deg", 3))) p += 3;
            int x = n / 100;
            if (*p == '%') { p++; if (k == 3) x = n / 100; else x = n / 10; }
            else if (k == 3) x = n;
            else if (k > 0) x = n / 10;
            v[k++] = x;
        }
        if (k < 3) return 0;
        int h = ((v[0] % 360) + 360) % 360, r, g, b;
        if (v[1] < 0) v[1] = 0; if (v[1] > 1000) v[1] = 1000; if (v[2] < 0) v[2] = 0; if (v[2] > 1000) v[2] = 1000;
        hsl_to_rgb(h, v[1], v[2], &r, &g, &b);
        int al = k == 4 ? (v[3] > 100 ? 255 : v[3] * 255 / 100) : 255;
        g_alpha = al;
        *out = (al < 8) ? -1 : (r << 16) | (g << 8) | b;
        return 1;
    }
    if (w_ieq(s, "transparent")) { *out = -1; return 1; }
    for (int i = 0; named[i].n; i++) if (w_ieq(s, named[i].n)) { *out = named[i].c; return 1; }
    return 0;
}

static const char *var_lookup(wpage *pg, const char *name, int nl) {
    for (cssvar *v = pg->vars; v; v = v->next)
        if (w_len(v->name) == nl && w_neq(v->name, name, nl)) return v->val;
    return 0;
}

static void var_define(wpage *pg, const char *name, char *val) {
    cssvar *v = (cssvar *)wa_alloc(&pg->css, sizeof(cssvar));
    if (!v) return;
    v->name = name; v->val = val; v->next = pg->vars; pg->vars = v;
}

static void expand_vars(wpage *pg, const char *in, char *out, int cap, int depth) {
    int o = 0;
    for (int i = 0; in[i] && o < cap - 1; ) {
        if (depth < 4 && w_nieq(in + i, "var(", 4)) {
            int j = i + 4, nd = 1, ns = j, ne = -1, fs = -1;
            while (in[j] && nd) {
                if (in[j] == '(') nd++;
                else if (in[j] == ')') { nd--; if (!nd) break; }
                else if (in[j] == ',' && nd == 1 && ne < 0) { ne = j; fs = j + 1; }
                j++;
            }
            int nend = ne >= 0 ? ne : j;
            while (ns < nend && w_isspace(in[ns])) ns++;
            while (nend > ns && w_isspace(in[nend - 1])) nend--;
            const char *v = var_lookup(pg, in + ns, nend - ns);
            char tmp[160]; tmp[0] = 0;
            if (v) w_scopy(tmp, sizeof tmp, v);
            else if (fs >= 0) {
                int fl = j - fs; if (fl > 159) fl = 159;
                for (int k = 0; k < fl; k++) tmp[k] = in[fs + k];
                tmp[fl] = 0;
            }
            char tmp2[160];
            expand_vars(pg, tmp, tmp2, sizeof tmp2, depth + 1);
            for (int k = 0; tmp2[k] && o < cap - 1; k++) out[o++] = tmp2[k];
            i = in[j] ? j + 1 : j;
        } else out[o++] = in[i++];
    }
    out[o] = 0;
}

static int is_ident(int c) { return w_isalpha(c) || w_isdigit(c) || c == '-' || c == '_' || (c & 0x80); }

static wsel *parse_complex(wpage *pg, const char *s, int n, int *spec) {
    wsel *last = 0;
    int i = 0, comb = 0, count = 0;
    *spec = 0;
    while (i < n) {
        int sawws = 0;
        while (i < n && w_isspace(s[i])) { i++; sawws = 1; }
        if (i >= n) break;
        if (s[i] == '>' || s[i] == '+' || s[i] == '~') {
            comb = s[i];
            i++;
            while (i < n && w_isspace(s[i])) i++;
        } else if (sawws && last) comb = ' ';
        if (++count > 64) return 0;
        wsel *c = (wsel *)wa_alloc(&pg->css, sizeof(wsel));
        if (!c) return 0;
        c->prev = last;
        c->comb = (uint8_t)(last ? (comb ? comb : ' ') : 0);
        comb = 0;
        int any = 0;
        if (i < n && s[i] == '*') { i++; any = 1; }
        else if (i < n && (w_isalpha(s[i]) || (s[i] & 0x80))) {
            int a = i;
            while (i < n && is_ident(s[i])) i++;
            char nm[40]; int l = i - a; if (l > 39) l = 39;
            for (int k = 0; k < l; k++) nm[k] = (char)w_lc(s[a + k]);
            nm[l] = 0;
            c->tag = wa_dup(&pg->css, nm, l); if (!c->tag) return 0;
            *spec += 1; any = 1;
        }
        while (i < n && !w_isspace(s[i]) && s[i] != '>' && s[i] != '+' && s[i] != '~') {
            if (s[i] == '#') {
                int a = ++i; while (i < n && is_ident(s[i])) i++;
                c->id = wa_dup(&pg->css, s + a, i - a); if (!c->id) return 0; *spec += 10000; any = 1;
            } else if (s[i] == '.') {
                int a = ++i; while (i < n && is_ident(s[i])) i++;
                if (c->ncls < 4) c->cls[c->ncls++] = wa_dup(&pg->css, s + a, i - a); else return 0;
                *spec += 100; any = 1;
            } else if (s[i] == '[') {
                int a = ++i;
                while (i < n && s[i] != ']' && s[i] != '=' && s[i] != '^' && s[i] != '$' && s[i] != '*' && s[i] != '~' && s[i] != '|') i++;
                int ae = i;
                int op = 0;
                const char *vv = 0;
                if (i < n && s[i] != ']') {
                    char o = s[i];
                    op = o == '=' ? 1 : o == '^' ? 3 : o == '$' ? 4 : o == '*' ? 5 : o == '|' ? 6 : 2;
                    if (o != '=') i++;
                    if (i < n && s[i] == '=') i++;
                    char qc = 0;
                    if (i < n && (s[i] == '"' || s[i] == '\'')) qc = s[i++];
                    int vs = i;
                    while (i < n && (qc ? s[i] != qc : s[i] != ']')) i++;
                    vv = wa_dup(&pg->css, s + vs, i - vs);
                    if (qc && i < n) i++;
                }
                while (i < n && s[i] != ']') i++;
                if (i < n) i++;
                if (c->nattr >= 2) return 0;
                if (c->nattr < 2) {
                    char nm[40]; int l = ae - a; if (l > 39) l = 39;
                    for (int k = 0; k < l; k++) nm[k] = (char)w_lc(s[a + k]);
                    nm[l] = 0;
                    c->an[c->nattr] = wa_dup(&pg->css, nm, l);
                    c->av[c->nattr] = vv;
                    c->aop[c->nattr] = (uint8_t)op;
                    c->nattr++;
                }
                *spec += 100; any = 1;
            } else if (s[i] == ':') {
                i++;
                int dbl = 0;
                if (i < n && s[i] == ':') { i++; dbl = 1; }
                int a = i;
                while (i < n && is_ident(s[i])) i++;
                int l = i - a, arg_a=-1,arg_b=-1;
                if (i < n && s[i] == '(') { int d = 1; arg_a=++i; while (i < n && d) { if (s[i] == '(') d++; else if (s[i] == ')') d--; i++; } if(d)return 0;arg_b=i-1; }
                if (!dbl && l == 11 && w_nieq(s + a, "first-child", 11)) c->states |= 1;
                else if (!dbl && l == 10 && w_nieq(s + a, "last-child", 10)) c->states |= 2;
                else if (!dbl && l == 4 && w_nieq(s + a, "root", 4)) c->states |= 4;
                else if (!dbl && l==5 && w_nieq(s+a,"focus",5)) c->states |= 8;
                else if (!dbl && l==7 && w_nieq(s+a,"checked",7)) c->states |= 16;
                else if (!dbl && l==8 && w_nieq(s+a,"disabled",8)) c->states |= 32;
                else if (!dbl && l==5 && w_nieq(s+a,"empty",5)) c->states |= 64;
                else if (!dbl && l==10 && w_nieq(s+a,"only-child",10)) c->states |= 3;
                else if (!dbl && l==9 && w_nieq(s+a,"nth-child",9) && arg_a>=0) {
                    char t[40];int k=0;
                    for(int j=arg_a;j<arg_b;j++)if(!w_isspace(s[j])){if(k>=39)return 0;t[k++]=(char)w_lc(s[j]);}
                    t[k]=0; int aa=0,bb=0,ni=w_find(t,"n");
                    if(w_eq(t,"odd"))aa=2,bb=1;
                    else if(w_eq(t,"even"))aa=2;
                    else if(ni>=0){
                        char *end=t+ni;*end=0;int used=0;aa=!ni||w_eq(t,"+")?1:w_eq(t,"-")?-1:w_atoi(t,&used);
                        if(ni && !used && !w_eq(t,"+") && !w_eq(t,"-"))return 0;
                        if(end[1]){bb=w_atoi(end+1,&used);if(!used || end[1+used])return 0;}
                    } else {int used=0;bb=w_atoi(t,&used);if(!used||t[used])return 0;}
                    if(aa>32767||aa< -32767||bb>32767||bb< -32767)return 0;
                    c->states|=128;c->nth_a=(int16_t)aa;c->nth_b=(int16_t)bb;
                }
                else c->pseudo = 4;
                *spec += 100; any = 1;
            } else { return 0; }
        }
        if (!any) return 0;
        last = c;
    }
    return pg->css.overflow ? 0 : last;
}

static int attr_match(const wnode *n, const char *an, const char *av, int op) {
    const char *v = dom_attr(n, an);
    if (!v) return 0;
    if (op == 0 || !av) return 1;
    int vl = w_len(v), al = w_len(av);
    switch (op) {
    case 1: return w_eq(v, av);
    case 3: return al <= vl && w_neq(v, av, al);
    case 4: return al <= vl && w_eq(v + vl - al, av);
    case 5: return w_find(v, av) >= 0;
    case 2: { for (int i=0; i<vl;) { while (i<vl && w_isspace(v[i])) i++; int a=i; while(i<vl && !w_isspace(v[i])) i++; if(i-a==al && al && w_neq(v+a,av,al)) return 1; } return 0; }
    case 6: return al<=vl && w_neq(v,av,al) && (vl==al || v[al]=='-');
    }
    return 0;
}

static wnode *prev_elem(wnode *n) { for (wnode *p = n->prev; p; p = p->prev) if (p->kind == 0) return p; return 0; }
static wnode *next_elem(wnode *n) { for (wnode *p = n->next; p; p = p->next) if (p->kind == 0) return p; return 0; }

static int match_compound(wpage *pg, wnode *n, const wsel *c) {
    if (n->kind != 0) return 0;
    if (c->tag && !w_eq(c->tag, n->name)) return 0;
    if (c->id) { const char *v = dom_attr(n, "id"); if (!v || !w_eq(v, c->id)) return 0; }
    for (int i = 0; i < c->ncls; i++) if (!dom_has_class(n, c->cls[i])) return 0;
    for (int i = 0; i < c->nattr; i++) if (!attr_match(n, c->an[i], c->av[i], c->aop[i])) return 0;
    if (c->pseudo == 4) return 0;
    if ((c->states&1) && prev_elem(n)) return 0;
    if ((c->states&2) && next_elem(n)) return 0;
    if ((c->states&4) && n!=pg->html) return 0;
    if ((c->states&8) && n!=pg->focus) return 0;
    if ((c->states&16) && !dom_attr(n,"checked") && !dom_attr(n,"selected")) return 0;
    if ((c->states&32) && !dom_attr(n,"disabled")) return 0;
    if(c->states&128){int idx=1;for(wnode *p=prev_elem(n);p;p=prev_elem(p))idx++;int d=idx-c->nth_b,a=c->nth_a;if(a?(d%a || d/a<0):d!=0)return 0;}
    if (c->states&64) for(wnode *t=n->first;t;t=t->next) if(t->kind==0 || (t->text && *t->text)) return 0;
    return 1;
}

static int match_sel(wpage *pg, wnode *n, const wsel *s) {
    if (!match_compound(pg, n, s)) return 0;
    if (!s->prev) return 1;
    switch (s->comb) {
    case '>': return n->parent && match_sel(pg, n->parent, s->prev);
    case '+': { wnode *p = prev_elem(n); return p && match_sel(pg, p, s->prev); }
    case '~': for (wnode *p=prev_elem(n);p;p=prev_elem(p)) if(match_sel(pg,p,s->prev)) return 1; return 0;
    default:
        for (wnode *a = n->parent; a; a = a->parent)
            if (a->kind == 0 && match_sel(pg, a, s->prev)) return 1;
        return 0;
    }
}

int css_match_simple(wnode *n, const char *sel, wpage *pg) {
    uint32_t mark = pg->css.used; int overflow = pg->css.overflow;
    int ok = 0, len = w_len(sel), a = 0, depth=0; char q=0;
    for (int i = 0; i <= len && !ok; i++) {
        if(i<len){char c=sel[i];if(q){if(c==92 && i+1<len){i++;continue;}if(c==q)q=0;}else if(c==39||c=='"')q=c;else if(c=='('||c=='[')depth++;else if(c==')'||c==']')depth--;}
        if (i == len || (sel[i] == ',' && !depth && !q)) {
            int b = i, spec;
            trim_range(sel, &a, &b);
            if (b > a) {
                wsel *s = parse_complex(pg, sel + a, b - a, &spec);
                if (s && match_sel(pg, n, s)) ok = 1;
            }
            a = i + 1;
        }
    }
    pg->css.used = mark; pg->css.overflow = overflow;
    return ok;
}

static int prop_id(const char *s, int n) {
    for (int i = 0; pnames[i].n; i++)
        if (w_len(pnames[i].n) == n && w_nieq(s, pnames[i].n, n)) return pnames[i].id;
    return P_NONE;
}

static wdecl *parse_decls(wpage *pg, const char *s, int n) {
    wdecl *head = 0, **tail = &head;
    int i = 0;
    while (i < n) {
        int a = i, depth = 0; char q = 0;
        while (i < n) {
            char c = s[i];
            if (q) { if (c == q) q = 0; }
            else if (c == '"' || c == '\'') q = c;
            else if (c == '(') depth++;
            else if (c == ')') { if (depth) depth--; }
            else if (c == ';' && !depth) break;
            i++;
        }
        int b = i; i++;
        trim_range(s, &a, &b);
        if (b <= a) continue;
        int colon = a;
        while (colon < b && s[colon] != ':') colon++;
        if (colon >= b) continue;
        int pa = a, pb = colon; trim_range(s, &pa, &pb);
        int va = colon + 1, vb = b; trim_range(s, &va, &vb);
        if (vb <= va) continue;
        int imp = 0;
        if (vb - va >= 10) {
            int k = vb;
            while (k > va && w_isspace(s[k - 1])) k--;
            if (k - va >= 10 && w_nieq(s + k - 10, "!important", 10)) { imp = 1; vb = k - 10; trim_range(s, &va, &vb); }
        }
        int custom = pb - pa >= 2 && s[pa] == '-' && s[pa + 1] == '-';
        int pid = custom ? P_NONE : prop_id(s + pa, pb - pa);
        if (!pid && !custom) continue;
        wdecl *d = (wdecl *)wa_alloc(&pg->css, sizeof(wdecl));
        if (!d) break;
        d->prop = (int16_t)pid; d->imp = (uint8_t)imp;
        d->val = wa_dup(&pg->css, s + va, vb - va);
        if (custom) d->custom = wa_dup(&pg->css, s + pa, pb - pa);
        if (!d->val || (custom && !d->custom)) break;
        *tail = d; tail = &d->next;
    }
    return head;
}

static int media_one(wpage *pg, const char *q, int n) {
    int a = 0, b = n; trim_range(q, &a, &b); q += a; n = b-a;
    if (!n) return 1;
    int i = 0, ok = 1, negate = 0;
    if (n >= 4 && w_nieq(q, "not ", 4)) { negate = 1; i = 4; }
    if (n-i >= 5 && w_nieq(q+i, "only ", 5)) i += 5;
    while (i < n && w_isspace(q[i])) i++;
    if (i < n && q[i] != '(') {
        int t = i; while (i < n && is_ident(q[i])) i++;
        if (!((i-t == 3 && w_nieq(q+t,"all",3)) || (i-t == 6 && w_nieq(q+t,"screen",6)))) ok = 0;
    }
    while (i < n) {
        while (i < n && w_isspace(q[i])) i++;
        if (i == n) break;
        if (n-i >= 3 && w_nieq(q+i,"and",3)) { i += 3; continue; }
        if (q[i++] != '(') return 0;
        int f = i; while (i < n && q[i] != ':' && q[i] != ')') i++;
        if (i >= n || q[i] != ':') return 0;
        int fe = i++, v = i; while (i < n && q[i] != ')') i++;
        if (i == n) return 0;
        int ve = i++; trim_range(q,&f,&fe); trim_range(q,&v,&ve);
        char key[48], val[80];
        if (fe-f >= (int)sizeof key || ve-v >= (int)sizeof val) return 0;
        int k; for(k=0;k<fe-f;k++) key[k]=(char)w_lc(q[f+k]); key[k]=0;
        for(k=0;k<ve-v;k++) val[k]=(char)w_lc(q[v+k]); val[k]=0;
        int width = pg->layout_w, height = pg->viewport_h;
        if (w_eq(key,"orientation")) ok &= w_eq(val,width > height ? "landscape" : "portrait");
        else if (w_eq(key,"prefers-color-scheme")) ok &= w_eq(val,"light");
        else if (w_eq(key,"prefers-reduced-motion")) ok &= w_eq(val,"no-preference");
        else {
            int mode = 0, size, px;
            const char *name=key;
            if (w_nieq(key,"min-",4)) { mode=1; name+=4; }
            else if (w_nieq(key,"max-",4)) { mode=2; name+=4; }
            if (w_eq(name,"width")) size=width;
            else if (w_eq(name,"height")) size=height;
            else return 0;
            if (parse_len(val,16,width,&px)!=L_PX) return 0;
            ok &= mode==1 ? size>=px : mode==2 ? size<=px : size==px;
        }
    }
    return negate ? !ok : ok;
}

int css_media_matches(wpage *pg, const char *q) {
    int a=0, depth=0;
    for (int i=0;;i++) {
        if (q[i]=='(') depth++;
        else if (q[i]==')') depth--;
        if (!q[i] || (q[i]==',' && !depth)) {
            if (media_one(pg,q+a,i-a)) return 1;
            if (!q[i]) break;
            a=i+1;
        }
    }
    return 0;
}

static void css_parse_depth(wpage *pg, const char *src, int len, int ua, int level) {
    if (level > 12 || len < 1) return;

    char *buf = (char *)web_raw_alloc((uint32_t)len + 1);
    if (!buf) return;
    int n = 0;
    for (int i = 0; i < len; i++) {
        if (src[i] == '/' && i + 1 < len && src[i + 1] == '*') {
            i += 2;
            while (i + 1 < len && !(src[i] == '*' && src[i + 1] == '/')) i++;
            i++;
            continue;
        }
        buf[n++] = src[i];
    }
    buf[n] = 0;
    int p = 0;
    while (p < n) {
        while (p < n && w_isspace(buf[p])) p++;
        if (p >= n) break;
        if (buf[p] == '@') {
            int start = p++;
            while (p < n && buf[p] != '{' && buf[p] != ';') p++;
            if (p == n) break;
            if (buf[p] == ';') { p++; continue; }
            int end = p, ba = ++p, depth = 1; char quote = 0;
            while (p < n && depth) {
                char c = buf[p++];
                if (quote) { if (c == '\\' && p < n) p++; else if (c == quote) quote=0; }
                else if (c == '"' || c == 39) quote=c;
                else if (c == '{') depth++;
                else if (c == '}') depth--;
            }
            if (!depth && end-start > 6 && w_nieq(buf+start,"@media",6) && (w_isspace(buf[start+6]) || buf[start+6]=='(')) {
                buf[end]=0;
                if (css_media_matches(pg,buf+start+6)) css_parse_depth(pg,buf+ba,p-ba-1,ua,level+1);
                buf[end]='{';
            }
            continue;
        }
        int sa = p;
        while (p < n && buf[p] != '{') p++;
        if (p >= n) break;
        int se = p;
        int ba = ++p, depth = 1;
        while (p < n && depth) { if (buf[p] == '{') depth++; else if (buf[p] == '}') depth--; p++; }
        int be = depth ? p : p - 1;
        wdecl *d = parse_decls(pg, buf + ba, be - ba);
        int a = sa, br = 0;
        for (int i = sa; i <= se; i++) {
            if (i < se && (buf[i] == '(' || buf[i] == '[')) br++;
            if (i < se && (buf[i] == ')' || buf[i] == ']')) br--;
            if (i == se || (buf[i] == ',' && br <= 0)) {
                int x = a, y = i;
                trim_range(buf, &x, &y);
                if (y > x && d) {
                    int spec = 0;
                    wsel *s = parse_complex(pg, buf + x, y - x, &spec);
                    wrule *r = (wrule *)wa_alloc(&pg->css, sizeof(wrule));
                    if (s && r) {
                        r->sel = s; r->decls = d;
                        r->key = (ua ? 0 : 1000000) + (spec > 999999 ? 999999 : spec);
                        r->order = pg->nrules++;
                        wrule **head = ua ? &pg->ua_rules : &pg->rules;
                        wrule **tail = ua ? &pg->ua_tail : &pg->rules_tail;
                        if (*tail) (*tail)->next = r; else *head = r;
                        *tail = r;
                    }
                }
                a = i + 1;
            }
        }
    }
    web_raw_free(buf);
}



void css_parse(wpage *pg, const char *src, int len, int ua) {
    css_parse_depth(pg,src,len,ua,0);
}

static void set_border_side(wstyle *st, int side, int w, int32_t c, int hasc) {
    st->bw[side] = (int16_t)w;
    if (hasc) st->bc[side] = c;
}

static int parse_font_size(const char *v, int parent_px, int *out) {
    static const struct { const char *n; int px; } kw[] = {
        {"xx-small", 9}, {"x-small", 10}, {"small", 13}, {"medium", 16}, {"large", 18}, {"x-large", 24},
        {"xx-large", 32}, {"smaller", -1}, {"larger", -2}, {0, 0}
    };
    for (int i = 0; kw[i].n; i++)
        if (w_ieq(v, kw[i].n)) {
            if (kw[i].px == -1) *out = parent_px * 5 / 6;
            else if (kw[i].px == -2) *out = parent_px * 6 / 5;
            else *out = kw[i].px;
            return 1;
        }
    int r;
    int k = parse_len(v, parent_px, g_vw, &r);
    if (k == L_PX) { *out = r; return 1; }
    if (k == L_PCT) { *out = parent_px * r / 100; return 1; }
    if (k == L_NUM) { *out = r; return 1; }
    return 0;
}

static int is_border_style(const char *t) {
    return w_eq(t, "solid") || w_eq(t, "dashed") || w_eq(t, "dotted") || w_eq(t, "double") ||
           w_eq(t, "groove") || w_eq(t, "ridge") || w_eq(t, "inset") || w_eq(t, "outset") || w_eq(t, "none") || w_eq(t, "hidden");
}

static void parse_border(const char *v, int base_px, int *w, int32_t *c, int *hasc, int *none) {
    const char *p = v; char t[80];
    *w = 3; *hasc = 0; *none = 0;
    for (;;) {
        p = next_tok(p, t, sizeof t);
        if (!t[0]) break;
        if (w_eq(t, "none") || w_eq(t, "hidden")) { *none = 1; continue; }
        if (is_border_style(t)) continue;
        if (w_eq(t, "thin")) { *w = 1; continue; }
        if (w_eq(t, "medium")) { *w = 3; continue; }
        if (w_eq(t, "thick")) { *w = 5; continue; }
        int r;
        int k = parse_len(t, base_px, g_vw, &r);
        if (k == L_PX || k == L_NUM) { *w = r; continue; }
        int32_t col;
        if (css_parse_color(t, &col)) { *c = col_alpha(col); *hasc = 1; }
    }
    if (*none) *w = 0;
}

static void set_box4(int16_t *dst[4], const char *v, int base_px, int allow_auto) {
    const char *p = v; char t[64]; int vals[4], n = 0;
    while (n < 4) {
        p = next_tok(p, t, sizeof t);
        if (!t[0]) break;
        int r = 0;
        int k = parse_len(t, base_px, g_vw, &r);
        if (k == L_AUTO && allow_auto) r = W_AUTO;
        else if (k == L_PCT) r = g_vw * r / 100;
        else if (k == L_FAIL || k == L_AUTO) r = 0;
        vals[n++] = r;
    }
    if (n == 0) return;
    int t_, r_, b_, l_;
    if (n == 1) t_ = r_ = b_ = l_ = vals[0];
    else if (n == 2) { t_ = b_ = vals[0]; r_ = l_ = vals[1]; }
    else if (n == 3) { t_ = vals[0]; r_ = l_ = vals[1]; b_ = vals[2]; }
    else { t_ = vals[0]; r_ = vals[1]; b_ = vals[2]; l_ = vals[3]; }
    *dst[0] = (int16_t)t_; *dst[1] = (int16_t)r_; *dst[2] = (int16_t)b_; *dst[3] = (int16_t)l_;
}

static void set_dim(const char *v, int base_px, int16_t *px, int16_t *pct, int allow_none_kw) {
    int r;
    int k = parse_len(v, base_px, g_vw, &r);
    if (k == L_PX || k == L_NUM) { *px = (int16_t)r; if (pct) *pct = -1; }
    else if (k == L_PCT) { *px = W_NONE; if (pct) *pct = (int16_t)r; }
    else if (k == L_AUTO || (allow_none_kw && w_eq(v, "none"))) { *px = W_NONE; if (pct) *pct = -1; }
}


static int split_args(const char *s, char args[][72], int maxa) {
    int na = 0, depth = 0, o = 0;
    for (; *s; s++) {
        char ch = *s;
        if (ch == '(') depth++;
        if (ch == ')') { if (depth == 0) break; depth--; }
        if (ch == ',' && depth == 0) { args[na][o] = 0; if (na < maxa - 1) na++; o = 0; continue; }
        if (o < 71) args[na][o++] = ch;
    }
    args[na][o] = 0;
    return na + 1;
}

static const char *skip_sp_(const char *s) { while (w_isspace(*s)) s++; return s; }

static void first_word(const char *s, char *out, int cap) {
    int o = 0, d = 0;
    s = skip_sp_(s);
    while (*s && !(w_isspace(*s) && d == 0) && o < cap - 1) { if (*s == '(') d++; if (*s == ')') d--; out[o++] = *s++; }
    out[o] = 0;
}

static int parse_gradient(wstyle *st, const char *v) {
    int idx = w_find(v, "gradient(");
    if (idx < 0) return 0;
    int radial = idx >= 7 && w_nieq(v + idx - 7, "radial-", 7);
    char args[12][72];
    int na = split_args(v + idx + 9, args, 12);
    int dir = 0, first = 0;
    const char *a0 = skip_sp_(args[0]);
    if (w_nieq(a0, "to ", 3)) {
        int r = w_find(a0, "right") >= 0, l = w_find(a0, "left") >= 0, b = w_find(a0, "bottom") >= 0, t = w_find(a0, "top") >= 0;
        if ((r || l) && (b || t)) dir = 4; else if (r) dir = 1; else if (l) dir = 3; else if (t) dir = 2; else dir = 0;
        first = 1;
    } else {
        int used, num;
        if (parse_num100(a0, &used, &num)) {
            const char *u = a0 + used;
            int deg = -1;
            if (w_nieq(u, "deg", 3)) deg = num / 100;
            else if (w_nieq(u, "turn", 4)) deg = (num * 360) / 100;
            else if (w_nieq(u, "grad", 4)) deg = (num * 9) / 1000;
            else if (w_nieq(u, "rad", 3)) deg = (num * 573) / 10000;
            if (deg >= 0) {
                deg %= 360;
                if (deg >= 340 || deg < 20) dir = 2;
                else if (deg >= 70 && deg < 110) dir = 1;
                else if (deg >= 160 && deg < 200) dir = 0;
                else if (deg >= 250 && deg < 290) dir = 3;
                else dir = 4;
                first = 1;
            }
        }
    }
    int32_t cols[10]; int nc = 0;
    for (int i = first; i < na && nc < 10; i++) {
        char tok[72]; first_word(args[i], tok, sizeof tok);
        int32_t c;
        if (!css_parse_color(tok, &c)) continue;
        if (c < 0) c = g_cur_backdrop; else if (g_alpha < 255) c = mix_rgb(g_cur_backdrop, c, g_alpha);
        cols[nc++] = c;
    }
    if (nc == 0) return 0;
    if (nc == 1) { st->gn = 0; st->bg = cols[0]; return 1; }
    if (nc <= 4) { st->gn = (uint8_t)nc; for (int i = 0; i < nc; i++) st->gcol[i] = cols[i]; }
    else { st->gn = 4; st->gcol[0] = cols[0]; st->gcol[1] = cols[(nc - 1) / 3]; st->gcol[2] = cols[(2 * (nc - 1)) / 3]; st->gcol[3] = cols[nc - 1]; }
    st->gdir = (uint8_t)(radial ? 0 : dir);
    st->bg = st->gcol[0];
    return 1;
}

static void parse_shadow(wstyle *st, const char *v) {
    st->sh_col = -1;
    if (w_ieq(v, "none") || w_find(v, "inset") >= 0) return;
    int nums[4] = {0, 0, 0, 0}, nn = 0;
    int32_t sc = -2; int al = 255;
    const char *p = v;
    for (;;) {
        p = skip_sp_(p);
        if (!*p || *p == ',') break;
        char tok[72]; int o = 0, d = 0;
        while (*p && !(w_isspace(*p) && d == 0) && !(*p == ',' && d == 0) && o < 70) { if (*p == '(') d++; if (*p == ')') d--; tok[o++] = *p++; }
        tok[o] = 0;
        int used, num; int32_t c;
        if ((tok[0] == '-' || tok[0] == '.' || w_isdigit(tok[0])) && parse_num100(tok, &used, &num)) { if (nn < 4) nums[nn++] = num / 100; }
        else if (css_parse_color(tok, &c)) { sc = c; al = g_alpha; }
    }
    if (nn < 2 || sc == -1) return;
    if (sc == -2) sc = st->color;
    int blur = nums[2] + nums[3] * 2; if (blur < 0) blur = 0; if (blur > 60) blur = 60;
    st->sh_dx = (int16_t)nums[0]; st->sh_dy = (int16_t)nums[1]; st->sh_blur = (int16_t)blur;
    st->sh_col = sc; st->sh_alpha = (uint8_t)al;
}

static void apply_decl(wpage *pg, wnode *n, wstyle *st, int prop, const char *raw, int parent_px, int phase) {
    char val[200];
    if (w_find(raw, "var(") >= 0) expand_vars(pg, raw, val, sizeof val, 0);
    else w_scopy(val, sizeof val, raw);
    int is_font = (prop == P_FONT_SIZE || prop == P_FONT);
    if (is_font != (phase == 0)) return;
    if (w_ieq(val, "inherit") || w_ieq(val, "initial") || w_ieq(val, "unset")) {
        if (!(w_ieq(val, "inherit") && prop == P_COLOR)) return;
        return;
    }
    int base = st->font_px;
    char t[96]; const char *p; int r;
    g_cur_backdrop = (n && n->parent) ? n->parent->st.backdrop : 0xFFFFFF;
    switch (prop) {
    case P_COLOR: { int32_t c; if (w_ieq(val, "currentcolor")) break; if (css_parse_color(val, &c)) st->color = c < 0 ? 0 : col_alpha(c); break; }
    case P_BGCOLOR: { int32_t c; if (css_parse_color(val, &c)) { st->gn = 0; st->bg = col_alpha(c); } break; }
    case P_BGIMAGE: { if (parse_gradient(st, val)) break; if (w_ieq(val, "none")) st->gn = 0; break; }
    case P_OPACITY: {
        int used, num;
        if (parse_num100(val, &used, &num)) {
            int pct = (val[used] == '%') ? num / 100 : num;
            if (pct < 0) pct = 0; if (pct > 100) pct = 100;
            st->opacity = (uint8_t)((pct * 255) / 100);
        }
        break; }
    case P_BOXSHADOW: parse_shadow(st, val); break;
    case P_BG:
        if (w_find(val, "gradient(") >= 0 && parse_gradient(st, val)) break;
        st->gn = 0;
        p = val;
        for (;;) {
            p = next_tok(p, t, sizeof t);
            if (!t[0]) break;
            int32_t c;
            if (css_parse_color(t, &c)) { st->bg = col_alpha(c); break; }
            if (w_nieq(t, "linear-gradient(", 16) || w_nieq(t, "radial-gradient(", 16)) {
                const char *q = t + 16;
                char u[64];
                while (*q) {
                    q = next_tok(q, u, sizeof u);
                    int l = w_len(u);
                    if (l && u[l - 1] == ',') u[--l] = 0;
                    if (l && u[l - 1] == ')') u[--l] = 0;
                    if (css_parse_color(u, &c)) { st->bg = c; break; }
                    if (!u[0]) break;
                }
                break;
            }
        }
        if (w_eq(val, "none")) st->bg = -1;
        break;
    case P_FONT_SIZE: { int px; if (parse_font_size(val, parent_px, &px)) st->font_px = (int16_t)(px < 6 ? 6 : px > 200 ? 200 : px); break; }
    case P_FONT:
        p = val;
        for (;;) {
            p = next_tok(p, t, sizeof t);
            if (!t[0]) break;
            if (w_eq(t, "bold") || w_eq(t, "bolder") || (w_isdigit(t[0]) && w_len(t) == 3 && t[0] >= '6')) st->bold = 1;
            else if (w_eq(t, "normal")) { }
            else if (w_eq(t, "italic") || w_eq(t, "oblique")) st->italic = 1;
            else {
                char *sl = t; while (*sl && *sl != '/') sl++;
                *sl = 0;
                int px;
                if (parse_font_size(t, parent_px, &px) && (w_isdigit(t[0]) || t[0] == '.')) { st->font_px = (int16_t)(px < 6 ? 6 : px > 200 ? 200 : px); break; }
            }
        }
        break;
    case P_FONT_WEIGHT:
        if (w_eq(val, "bold") || w_eq(val, "bolder")) st->bold = 1;
        else if (w_eq(val, "normal") || w_eq(val, "lighter")) st->bold = 0;
        else if (w_isdigit(val[0])) st->bold = w_atoi(val, 0) >= 600;
        break;
    case P_FONT_STYLE: st->italic = w_eq(val, "italic") || w_eq(val, "oblique"); break;
    case P_TEXT_DECO:
        if (w_find(val, "none") >= 0) { st->underline = 0; st->strike = 0; }
        else { if (w_find(val, "underline") >= 0) st->underline = 1; if (w_find(val, "line-through") >= 0) st->strike = 1; }
        break;
    case P_TEXT_ALIGN:
        if (w_ieq(val, "center") || w_ieq(val,"-webkit-center") || w_ieq(val,"-moz-center")) st->align = 1;
        else if (w_ieq(val, "right") || w_ieq(val, "end") || w_ieq(val,"-webkit-right")) st->align = 2;
        else if (w_ieq(val, "left") || w_ieq(val, "start") || w_ieq(val, "justify") || w_ieq(val,"-webkit-left")) st->align = 0;
        break;
    case P_POSITION:
        st->pos = w_eq(val, "relative") ? 1 : w_eq(val, "absolute") ? 2 : w_eq(val, "fixed") ? 3 : 0;
        break;
    case P_TOP: case P_RIGHT: case P_BOTTOM: case P_LEFT: {
        int oi = prop == P_TOP ? 0 : prop == P_RIGHT ? 1 : prop == P_BOTTOM ? 2 : 3;
        int ok_ = parse_len(val, base, g_vw, &r);
        if (ok_ == L_AUTO) { st->off[oi] = W_AUTO; st->off_pct[oi] = -1; }
        else if (ok_ == L_PCT) { st->off[oi] = 0; st->off_pct[oi] = (int16_t)r; }
        else if (ok_ == L_PX || ok_ == L_NUM) { st->off[oi] = (int16_t)r; st->off_pct[oi] = -1; }
        break;
    }
    case P_DISPLAY: {
        uint8_t prev_inline=st->inline_layout;
        st->inline_layout=0;
        if (w_eq(val, "none")) st->display = D_NONE;
        else if (w_eq(val, "block")) st->display = D_BLOCK;
        else if (w_eq(val, "inline")) st->display = D_INLINE;
        else if (w_eq(val, "inline-block")) st->display = D_INLINE_BLOCK;
        else if (w_eq(val,"inline-flex") || w_eq(val,"inline-grid")) {st->display=D_INLINE_BLOCK;st->inline_layout=w_eq(val,"inline-flex")?1:2;}
        else if (w_eq(val, "list-item")) st->display = D_LIST_ITEM;
        else if (w_eq(val, "flex")) st->display = D_FLEX;
        else if (w_eq(val, "grid")) st->display = D_GRID;
        else if (w_eq(val, "table")) st->display = D_TABLE;
        else if (w_eq(val, "table-row")) st->display = D_TABLE_ROW;
        else if (w_eq(val, "table-cell")) st->display = D_TABLE_CELL;
        else if (w_eq(val, "table-row-group") || w_eq(val, "table-header-group") || w_eq(val, "table-footer-group")) st->display = D_TABLE_GROUP;
        else if (w_eq(val, "contents")) st->display = D_BLOCK;
        else st->inline_layout=prev_inline;
        break; }
    case P_MARGIN: { int16_t *d[4] = { &st->mt, &st->mr, &st->mb, &st->ml }; set_box4(d, val, base, 1); break; }
    case P_MARGIN_INLINE: {
        p=next_tok(val,t,sizeof t);int k=parse_len(t,base,g_vw,&r);
        if(k==L_AUTO)r=W_AUTO;else if(k==L_PCT)r=g_vw*r/100;else if(k==L_FAIL)break;
        int a=r; p=next_tok(p,t,sizeof t);
        if(*t){k=parse_len(t,base,g_vw,&r);if(k==L_AUTO)r=W_AUTO;else if(k==L_PCT)r=g_vw*r/100;else if(k==L_FAIL)break;}else r=a;
        st->ml=(int16_t)a;st->mr=(int16_t)r;break;}
    case P_MARGIN_T: case P_MARGIN_R: case P_MARGIN_B: case P_MARGIN_L: {
        int k = parse_len(val, base, g_vw, &r);
        if (k == L_AUTO) r = W_AUTO; else if (k == L_PCT) r = g_vw * r / 100; else if (k == L_FAIL) break;
        if (prop == P_MARGIN_T) st->mt = (int16_t)r; else if (prop == P_MARGIN_R) st->mr = (int16_t)r;
        else if (prop == P_MARGIN_B) st->mb = (int16_t)r; else st->ml = (int16_t)r;
        break; }
    case P_PADDING: { int16_t *d[4] = { &st->pt, &st->pr, &st->pb, &st->pl }; set_box4(d, val, base, 0); break; }
    case P_PADDING_T: case P_PADDING_R: case P_PADDING_B: case P_PADDING_L: {
        int k = parse_len(val, base, g_vw, &r);
        if (k == L_PCT) r = g_vw * r / 100; else if (k == L_FAIL || k == L_AUTO) break;
        if (prop == P_PADDING_T) st->pt = (int16_t)r; else if (prop == P_PADDING_R) st->pr = (int16_t)r;
        else if (prop == P_PADDING_B) st->pb = (int16_t)r; else st->pl = (int16_t)r;
        break; }
    case P_BORDER: case P_BORDER_T: case P_BORDER_R: case P_BORDER_B: case P_BORDER_L: {
        int w, hasc, none; int32_t c = -1;
        parse_border(val, base, &w, &c, &hasc, &none);
        if (prop == P_BORDER) { for (int i = 0; i < 4; i++) set_border_side(st, i, w, c, hasc || none); }
        else set_border_side(st, prop - P_BORDER_T, w, c, hasc);
        break; }
    case P_BORDER_COLOR: {
        int32_t c; p = next_tok(val, t, sizeof t);
        if (css_parse_color(t, &c)) for (int i = 0; i < 4; i++) st->bc[i] = col_alpha(c);
        break; }
    case P_BORDER_WIDTH: {
        p = next_tok(val, t, sizeof t);
        int k = parse_len(t, base, g_vw, &r);
        if (w_eq(t, "thin")) { k = L_PX; r = 1; } else if (w_eq(t, "thick")) { k = L_PX; r = 5; }
        if (k == L_PX || k == L_NUM) for (int i = 0; i < 4; i++) st->bw[i] = (int16_t)r;
        break; }
    case P_BORDER_STYLE:
        if (w_find(val, "none") == 0 || w_eq(val, "hidden")) for (int i = 0; i < 4; i++) st->bw[i] = 0;
        break;
    case P_WIDTH: set_dim(val, base, &st->width, &st->width_pct, 0); break;
    case P_HEIGHT: set_dim(val, base, &st->height, &st->height_pct, 0); break;
    case P_MAXW: set_dim(val, base, &st->maxw, &st->maxw_pct, 1); break;
    case P_MINW: { int k = parse_len(val, base, g_vw, &r); if (k == L_PX || k == L_NUM) st->minw = (int16_t)r; break; }
    case P_MINH: { int k = parse_len(val, base, g_vw, &r); if (k == L_PX || k == L_NUM) st->minh = (int16_t)r; else if (k == L_PCT) st->minh = (int16_t)(g_vh * r / 100); break; }
    case P_LINE_H: {
        int used, nn;
        if (w_eq(val, "normal")) { st->line_h = 0; break; }
        if (parse_num100(val, &used, &nn) && !val[used]) st->line_h = (int16_t)(st->font_px * nn / 100);
        else {
            int k = parse_len(val, base, g_vw, &r);
            if (k == L_PX) st->line_h = (int16_t)r; else if (k == L_PCT) st->line_h = (int16_t)(st->font_px * r / 100);
        }
        break; }
    case P_WS: st->ws_pre = w_eq(val, "pre") || w_eq(val, "pre-wrap") || w_eq(val, "pre-line"); break;
    case P_LIST: case P_LIST_TYPE:
        if (w_find(val, "none") >= 0) st->list_style = 2;
        else if (w_find(val, "decimal") >= 0) st->list_style = 1;
        else if (w_find(val, "disc") >= 0 || w_find(val, "circle") >= 0 || w_find(val, "square") >= 0) st->list_style = 0;
        break;
    case P_BOXSIZING: st->box_border = w_eq(val, "border-box"); break;
    case P_RADIUS: { p = next_tok(val, t, sizeof t); int k = parse_len(t, base, g_vw, &r); if (k == L_PX || k == L_NUM) st->radius = (uint8_t)(r > 255 ? 255 : r < 0 ? 0 : r); else if (k == L_PCT) st->radius = (uint8_t)(r > 50 ? 255 : 0); break; }
    case P_FLEX_DIR: st->flex_dir = w_find(val, "column") == 0; break;
    case P_FLEX_FLOW:
        st->flex_dir = w_find(val, "column") >= 0; st->flex_wrap = w_find(val, "wrap") >= 0 && w_find(val, "nowrap") < 0; break;
    case P_JUSTIFY:
        st->justify = w_eq(val, "center") ? 1 : (w_eq(val, "flex-end") || w_eq(val, "end")) ? 2 :
                      w_eq(val, "space-between") ? 3 : w_eq(val, "space-around") ? 4 : w_eq(val,"space-evenly") ? 5 : 0; break;
    case P_ALIGN_ITEMS: case P_JUSTIFY_ITEMS: case P_PLACE_ITEMS: {
        p=next_tok(val,t,sizeof t);
        int a=w_ieq(t,"center")?1:(w_ieq(t,"end")||w_ieq(t,"flex-end"))?2:(w_ieq(t,"start")||w_ieq(t,"flex-start"))?3:0;
        if(prop!=P_JUSTIFY_ITEMS)st->align_items=(uint8_t)a;
        if(prop==P_JUSTIFY_ITEMS)st->justify_items=(uint8_t)a;
        if(prop==P_PLACE_ITEMS){p=next_tok(p,t,sizeof t); if(*t)a=w_ieq(t,"center")?1:(w_ieq(t,"end")||w_ieq(t,"flex-end"))?2:(w_ieq(t,"start")||w_ieq(t,"flex-start"))?3:0;st->justify_items=(uint8_t)a;}
        break;}
    case P_FLEX_WRAP: st->flex_wrap = w_eq(val, "wrap") || w_eq(val, "wrap-reverse"); break;
    case P_GAP: case P_ROW_GAP: case P_COL_GAP: {
        p=next_tok(val,t,sizeof t); int k=parse_len(t,base,g_vw,&r);
        if(k!=L_PX && k!=L_NUM)break;if(r<0)r=0;
        if(prop!=P_COL_GAP)st->row_gap=(int16_t)r;
        if(prop!=P_ROW_GAP)st->gap=(int16_t)r;
        if(prop==P_GAP){p=next_tok(p,t,sizeof t);if(*t){k=parse_len(t,base,g_vw,&r);if(k==L_PX||k==L_NUM)st->gap=(int16_t)(r<0?0:r);}}
        break;}
    case P_FLEX_BASIS: set_dim(val,base,&st->flex_basis,&st->flex_basis_pct,0);break;
    case P_FLEX_GROW: case P_FLEX_SHRINK: {
        int used,nn;if(parse_num100(val,&used,&nn)&&!val[used]&&nn>=0){int v=nn>10000?10000:nn;if(prop==P_FLEX_GROW)st->flex_grow=(int16_t)v;else st->flex_shrink=(int16_t)v;}break;}
    case P_FLEX: {
        if(w_eq(val,"none")){st->flex_grow=0;st->flex_shrink=0;st->flex_basis=st->flex_basis_pct=W_NONE;break;}
        if(w_eq(val,"auto")||w_eq(val,"initial")){st->flex_grow=w_eq(val,"auto")?100:0;st->flex_shrink=100;st->flex_basis=st->flex_basis_pct=W_NONE;break;}
        p=next_tok(val,t,sizeof t);int used,nn;
        if(parse_num100(t,&used,&nn)&&!t[used]&&nn>=0){
            st->flex_grow=(int16_t)(nn>10000?10000:nn);st->flex_shrink=100;st->flex_basis=0;st->flex_basis_pct=-1;
            p=next_tok(p,t,sizeof t);if(!*t)break;
            if(parse_num100(t,&used,&nn)&&!t[used]&&nn>=0){st->flex_shrink=(int16_t)(nn>10000?10000:nn);p=next_tok(p,t,sizeof t);}
            if(*t)set_dim(t,base,&st->flex_basis,&st->flex_basis_pct,0);
        }else {st->flex_grow=st->flex_shrink=100;set_dim(t,base,&st->flex_basis,&st->flex_basis_pct,0);}
        break;}
    case P_GRID_COLS: {
        int cols = 0;
        p = val;
        for (;;) {
            p = next_tok(p, t, sizeof t);
            if (!t[0]) break;
            if (w_nieq(t, "repeat(", 7)) { int c = w_atoi(t + 7, 0); cols += c > 0 ? c : 1; }
            else cols++;
        }
        st->grid_cols = (int16_t)cols; break; }
    case P_VISIBILITY: st->visible = !(w_eq(val, "hidden") || w_eq(val, "collapse")); break;
    case P_TEXT_TRANSFORM: st->text_transform = w_eq(val, "uppercase") ? 1 : w_eq(val, "lowercase") ? 2 : 0; break;
    case P_FLOAT: st->float_ = !w_eq(val, "none"); break;
    case P_COLLAPSE: st->collapse = w_eq(val, "collapse"); break;
    }
}

static const char ua_css[] =
    "head,script,style,title,meta,link,template,noscript,option,datalist{display:none}"
    "html,body,div,section,article,header,footer,nav,aside,main,form,fieldset,figure,figcaption,address,"
    "details,summary,dl,dd,dt,center,blockquote,p,h1,h2,h3,h4,h5,h6,pre,ul,ol,hr,legend{display:block}"
    "body{margin:8px}"
    "[hidden]{display:none}"
    "p{margin:16px 0}"
    "h1{font-size:2em;font-weight:bold;margin:.67em 0}"
    "h2{font-size:1.5em;font-weight:bold;margin:.83em 0}"
    "h3{font-size:1.17em;font-weight:bold;margin:1em 0}"
    "h4{font-weight:bold;margin:1.33em 0}"
    "h5{font-size:.83em;font-weight:bold;margin:1.67em 0}"
    "h6{font-size:.67em;font-weight:bold;margin:2.33em 0}"
    "ul,ol{padding-left:40px;margin:1em 0}"
    "ul ul,ul ol,ol ul,ol ol{margin:0}"
    "ol{list-style-type:decimal}"
    "li{display:list-item}"
    "dd{margin-left:40px}"
    "blockquote{margin:1em 40px}"
    "pre{white-space:pre;margin:1em 0}"
    "b,strong,th,dt{font-weight:bold}"
    "i,em,cite,var,dfn,address{font-style:italic}"
    "u,ins{text-decoration:underline}"
    "a{color:#0000ee;text-decoration:underline}"
    "hr{margin:8px 0;height:1px;background:#999}"
    "table{display:table;margin:0}"
    "tr{display:table-row}"
    "td,th{display:table-cell;padding:1px}"
    "th{text-align:center}"
    "thead,tbody,tfoot{display:table-row-group}"
    "small{font-size:.83em}big{font-size:1.17em}sub,sup{font-size:.83em}"
    "mark{background:#ffff00}"
    "center{text-align:center}"
    "img{display:inline-block}"
    "button,input,select,textarea{display:inline-block}"
    "button{padding:4px 12px;background:#e1e1e1;border:1px solid #888888;text-align:center}"
    "input,textarea,select{padding:3px 4px;border:1px solid #767676;background:#ffffff}"
    "input[type=submit],input[type=button],input[type=reset]{padding:4px 12px;background:#e1e1e1;border:1px solid #888888;text-align:center}"
    "input[type=checkbox],input[type=radio]{padding:0;border:0;background:none}"
    "legend{padding:0 2px}"
    "fieldset{margin:0 2px;padding:6px;border:1px solid #888888}";

static void default_style(wstyle *st) {
    for (unsigned i = 0; i < sizeof *st; i++) ((uint8_t *)st)[i] = 0;
    st->color = 0; st->bg = -1; st->font_px = 16; st->display = D_INLINE; st->visible = 1;
    st->width = st->height = st->maxw = st->minw = st->minh = W_NONE;
    st->width_pct = st->maxw_pct = st->height_pct = -1;
    for (int i = 0; i < 4; i++) st->bc[i] = -1;
    st->flex_shrink=100; st->flex_basis=st->flex_basis_pct=W_NONE;
    st->opacity = 255; st->sh_col = -1; st->backdrop = 0xFFFFFF;
    for (int i = 0; i < 4; i++) { st->off[i] = W_AUTO; st->off_pct[i] = -1; }
}

static void inherit_style(wstyle *st, const wstyle *p) {
    st->color = p->color; st->font_px = p->font_px; st->bold = p->bold; st->italic = p->italic;
    st->underline = p->underline; st->align = p->align; st->ws_pre = p->ws_pre; st->line_h = p->line_h;
    st->list_style = p->list_style; st->visible = p->visible; st->text_transform = p->text_transform;
    st->strike = p->strike;
}

#define MATCH_MAX 128

static void apply_list(wpage *pg, wnode *n, wstyle *st, int parent_px, wrule **m, int cnt, int imp) {
    for (int phase = 0; phase < 2; phase++)
        for (int i = 0; i < cnt; i++)
            for (wdecl *d = m[i]->decls; d; d = d->next)
                if (d->imp == imp && !d->custom) apply_decl(pg, n, st, d->prop, d->val, parent_px, phase);
}

static void apply_inline(wpage *pg, wnode *n, wstyle *st, int parent_px, int imp, wdecl *d) {
    for (int phase = 0; phase < 2; phase++)
        for (wdecl *x = d; x; x = x->next)
            if (x->imp == imp && !x->custom) apply_decl(pg, n, st, x->prop, x->val, parent_px, phase);
}

static void apply_presentational(wpage *pg, wnode *n, wstyle *st, int parent_px) {
    const char *v;
    if ((v = dom_attr(n, "bgcolor"))) apply_decl(pg, n, st, P_BGCOLOR, v, parent_px, 1);
    if (n->tag == TAG_FONT) {
        if ((v = dom_attr(n, "color"))) apply_decl(pg, n, st, P_COLOR, v, parent_px, 1);
    }
    if ((v = dom_attr(n, "text")) && n->tag == TAG_BODY) apply_decl(pg, n, st, P_COLOR, v, parent_px, 1);
    if ((v = dom_attr(n, "align"))) apply_decl(pg, n, st, P_TEXT_ALIGN, v, parent_px, 1);
    if (n->tag == TAG_TD || n->tag == TAG_TH) {
        if ((v = dom_attr(n, "width"))) { char t[20]; w_scopy(t, sizeof t, v); if (t[w_len(t) - 1] != '%') w_scat(t, sizeof t, "px"); apply_decl(pg, n, st, P_WIDTH, t, parent_px, 1); }
        if ((v = dom_attr(n, "valign"))) { }
    }
    if (n->tag == TAG_TABLE) {
        if ((v = dom_attr(n, "width"))) { char t[20]; w_scopy(t, sizeof t, v); if (t[w_len(t) - 1] != '%') w_scat(t, sizeof t, "px"); apply_decl(pg, n, st, P_WIDTH, t, parent_px, 1); }
    }
}

static void apply_table_attrs(wnode *n, wstyle *st) {
    if (n->tag != TAG_TD && n->tag != TAG_TH) return;
    wnode *t = n->parent;
    while (t && t->tag != TAG_TABLE) t = t->parent;
    if (!t) return;
    const char *b = dom_attr(t, "border");
    if (b && w_atoi(b, 0) > 0) for (int i = 0; i < 4; i++) { st->bw[i] = 1; st->bc[i] = 0x808080; }
    const char *cp = dom_attr(t, "cellpadding");
    if (cp) { int v = w_atoi(cp, 0); st->pt = st->pr = st->pb = st->pl = (int16_t)v; }
}

static void style_node(wpage *pg, wnode *n, const wstyle *parent) {
    wstyle *st = &n->st;
    default_style(st);
    int parent_px = 16;
    if (parent) { inherit_style(st, parent); parent_px = parent->font_px; }
    if (n->kind == 1) return;
    pg->vars = n->parent ? n->parent->css_vars : 0;

    wrule **m = pg->match_buf;
    int cnt = 0;
    for (int origin = 0; origin < 2; origin++)
        for (wrule *r = origin ? pg->rules : pg->ua_rules; r; r = r->next) {
            if (!match_sel(pg, n, r->sel)) continue;
            if (cnt >= MATCH_MAX) break;
            int j = cnt++;
            while (j > 0 && (m[j - 1]->key > r->key || (m[j - 1]->key == r->key && m[j - 1]->order > r->order))) { m[j] = m[j - 1]; j--; }
            m[j] = r;
        }
    int ua_cnt = 0;
    while (ua_cnt < cnt && m[ua_cnt]->key < 1000000) ua_cnt++;

    const char *in = dom_attr(n, "style");
    wdecl *inline_d = in ? parse_decls(pg, in, w_len(in)) : 0;
    for (int imp = 0; imp < 2; imp++) {
        for (int i = 0; i < cnt; i++)
            for (wdecl *d = m[i]->decls; d; d = d->next)
                if (d->custom && d->imp == imp) var_define(pg, d->custom, d->val);
        for (wdecl *d = inline_d; d; d = d->next)
            if (d->custom && d->imp == imp) var_define(pg, d->custom, d->val);
    }
    n->css_vars = pg->vars;
    apply_list(pg, n, st, parent_px, m, ua_cnt, 0);
    apply_presentational(pg, n, st, parent_px);
    apply_table_attrs(n, st);
    apply_list(pg, n, st, parent_px, m + ua_cnt, cnt - ua_cnt, 0);
    apply_inline(pg, n, st, parent_px, 0, inline_d);
    apply_list(pg, n, st, parent_px, m, cnt, 1);
    apply_inline(pg, n, st, parent_px, 1, inline_d);

    if (n->tag == TAG_INPUT) {
        const char *t = dom_attr(n, "type");
        if (t && w_ieq(t, "hidden")) st->display = D_NONE;
    }
    /* absolute/fixed boxes are taken out of normal flow; lay_abs() places them later */
    st->abs_disp = 0;
    if (st->pos >= 2 && st->display != D_NONE) {
        int d = st->display;
        if (d == D_INLINE || d == D_INLINE_BLOCK) d = D_BLOCK;
        st->abs_disp = (uint8_t)d;
        st->display = D_NONE;
    }
    if (n->tag == TAG_PRE || n->tag == TAG_CODE) {  }

    {
        int32_t pbd = parent ? parent->backdrop : 0xFFFFFF;
        if (st->opacity < 255) {
            int a = st->opacity;
            if (st->bg >= 0) st->bg = mix_rgb(pbd, st->bg, a);
            for (int i = 0; i < st->gn; i++) st->gcol[i] = mix_rgb(pbd, st->gcol[i], a);
            st->color = mix_rgb(pbd, st->color, a);
            for (int i = 0; i < 4; i++) if (st->bc[i] >= 0) st->bc[i] = mix_rgb(pbd, st->bc[i], a);
            if (st->sh_col >= 0) st->sh_alpha = (uint8_t)((st->sh_alpha * a) / 255);
        }
        if (st->gn >= 2) st->backdrop = mix_rgb(st->gcol[0], st->gcol[st->gn - 1], 128);
        else st->backdrop = st->bg >= 0 ? st->bg : pbd;
    }
}

static int is_block_level(const wnode *c) {
    if (c->kind != 0) return 0;
    int d = c->st.display;
    return d == D_BLOCK || d == D_LIST_ITEM || d == D_FLEX || d == D_GRID || d == D_TABLE;
}

void css_cascade(wpage *pg) {
    wa_reset(&pg->css);
    pg->vars = 0;
    pg->rules = pg->rules_tail = 0;
    pg->ua_rules = pg->ua_tail = 0;
    pg->nrules = 0;
    g_vw = pg->layout_w > 0 ? pg->layout_w : 800;
    g_vh = pg->viewport_h > 0 ? pg->viewport_h : 600;
    if (!pg->match_buf) pg->match_buf = (wrule **)web_raw_alloc(sizeof(wrule *) * MATCH_MAX);
    if (!pg->match_buf) return;

    css_parse(pg, ua_css, (int)sizeof ua_css - 1, 1);
    wnode *root = pg->html;
    for (wnode *c = root; c; ) {
        if (c->kind == 0 && c->tag == TAG_STYLE) {
            for (wnode *t = c->first; t; t = t->next) if (t->kind == 1) css_parse(pg, t->text, w_len(t->text), 0);
        } else if (c->kind == 0 && c->tag == TAG_LINK && pg->host && pg->host->fetch) {
            const char *rel = dom_attr(c, "rel"), *href = dom_attr(c, "href");
            if (rel && href && w_ieq(rel, "stylesheet")) {
                const char *media=dom_attr(c,"media");
                if (!media || css_media_matches(pg,media)) {
                char url[768];
                web_resolve_url(pg->url, href, url, sizeof url);
                if (c->css_url && w_eq(c->css_url, url)) {
                    if (c->css_cached) css_parse(pg, c->css_cached, w_len(c->css_cached), 0);
                } else {
                c->css_url = wa_dup(&pg->doc, url, -1); c->css_cached = 0;
                char *buf = (char *)web_raw_alloc(65536);
                if (buf) {
                    int got = pg->host->fetch(pg->host->user, url, buf, 65535);
                    if (pg->host->log) {
                        char m[300], t[16];
                        w_scopy(m, sizeof m, "css "); w_scat(m, sizeof m, url);
                        w_scat(m, sizeof m, " -> "); w_itoa(got, t); w_scat(m, sizeof m, t);
                        pg->host->log(pg->host->user, 0, m);
                    }
                    if (got > 0) {
                        char *cv = (char *)web_raw_alloc((uint32_t)got + 1);
                        if (cv) { web_utf8_to_1251(buf, got, cv, got + 1); c->css_cached = wa_dup(&pg->doc, cv, -1); css_parse(pg, cv, w_len(cv), 0); web_raw_free(cv); }
                    }
                    web_raw_free(buf);
                }
                }
                }
            }
        }
        if (c->first) c = c->first;
        else { while (c && c != root && !c->next) c = c->parent; if (!c || c == root) break; c = c->next; }
    }

    wnode *c = pg->html;
    style_node(pg, c, 0);
    while (c) {
        if (c->first) {
            c = c->first;
            style_node(pg, c, &c->parent->st);
        } else {
            for (;;) {
                if (c == pg->html) { c = 0; break; }
                if (c->next) { c = c->next; style_node(pg, c, &c->parent->st); break; }
                c = c->parent;
                if (c->kind == 0 && c->st.display == D_INLINE) {
                    for (wnode *k = c->first; k; k = k->next) if (is_block_level(k)) { c->st.display = D_BLOCK; break; }
                }
            }
        }
    }
    pg->need_style = 0;
}

void css_apply_inline_prop(wnode *n, const char *prop, const char *val) {
    (void)n; (void)prop; (void)val;
}
