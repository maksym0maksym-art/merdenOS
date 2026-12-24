#include "web.h"

extern const uint8_t font8x18[256][18];

#define K_BACKSPACE 0x100
#define K_ENTER     0x101
#define K_TAB       0x102
#define K_ESC       0x103
#define K_UP        0x105
#define K_DOWN      0x106
#define K_LEFT      0x107
#define K_RIGHT     0x108
#define K_HOME      0x109
#define K_END       0x10A
#define K_DELETE    0x10B

#define MAX_ITEMS   40000
#define FRAG_MAX    1024
#define MAX_DEPTH   28

static wpage *P;
static int g_depth;
static int g_trail;
static int g_overflow;

int web_cell_w(int px) { return (12 * px + 12) / 24; }
static int glyph_h(int px) { return px > 0 ? px : 1; }
int web_line_h(int px) { return px <= 20 ? 22 : px + px / 4; }
static int line_of(const wstyle *st) { return st->line_h > 0 ? st->line_h : web_line_h(st->font_px); }
static int imax(int a, int b) { return a > b ? a : b; }
static int imin(int a, int b) { return a < b ? a : b; }

static int add_item(int kind, int x, int y, int w, int h, int32_t color, wnode *node) {
    if (P->nitems >= MAX_ITEMS) { g_overflow = 1; return MAX_ITEMS - 1; }
    if (P->nitems >= P->capitems) {
        int nc = P->capitems ? P->capitems * 2 : 1024;
        if (nc > MAX_ITEMS) nc = MAX_ITEMS;
        witem *ni = (witem *)web_raw_alloc((uint32_t)nc * sizeof(witem));
        if (!ni) { g_overflow = 1; return P->capitems - 1; }
        for (int i = 0; i < P->nitems; i++) ni[i] = P->items[i];
        if (P->items) web_raw_free(P->items);
        P->items = ni; P->capitems = nc;
    }
    int i = P->nitems++;
    witem *it = &P->items[i];
    it->kind = (uint8_t)kind; it->bold = 0; it->ul = 0; it->px = 16;
    it->x = x; it->y = y; it->w = w; it->h = h; it->color = color;
    it->text = 0; it->len = 0; it->node = node; it->img = 0; it->iw = it->ih = 0;
    return i;
}

static void translate(int from, int to, int dx, int dy) {
    for (int i = from; i < to && i < P->nitems; i++) { P->items[i].x += dx; P->items[i].y += dy; }
}

/* A translated item range must also move DOM geometry used by focus and JS. */
static void move_subtree(wnode *root,int dx,int dy) {
    if(!dx&&!dy)return;
    wnode *c=root;
    while(c){
        if(c->kind==0 && c->st.display!=D_NONE){c->bx+=dx;c->by+=dy;c->ly+=dy;}
        if(c->kind==0 && c->st.display!=D_NONE && c->first){c=c->first;continue;}
        while(c!=root && !c->next)c=c->parent;
        if(c==root)break;
        c=c->next;
    }
}
static void move_box(wnode *n,int from,int to,int dx,int dy){
    translate(from,to,dx,dy);move_subtree(n,dx,dy);
}
static int align_offset(int align,int room){return room>0?(align==1?room/2:align==2?room:0):0;}
static int inner_target_h(const wstyle *s){
    int extra=s->pt+s->pb+s->bw[0]+s->bw[2];
    int h=s->height>=0?s->height-(s->box_border?extra:0):0;
    int m=s->minh>=0?s->minh-(s->box_border?extra:0):0;
    return imax(0,imax(h,m));
}
static void patch_box(wnode *n, int bx, int y, int bw, int h) {
    if (n->box_item < 0) return;
    const wstyle *st = &n->st;
    witem *it = &P->items[n->box_item];
    int vis = st->visible;
    it[0].x = bx; it[0].y = y; it[0].w = bw; it[0].h = h; it[0].color = vis ? st->bg : -1;
    int t = st->bw[0], r = st->bw[1], b = st->bw[2], l = st->bw[3];
    int32_t c0 = st->bc[0] < 0 ? st->color : st->bc[0];
    int32_t c1 = st->bc[1] < 0 ? st->color : st->bc[1];
    int32_t c2 = st->bc[2] < 0 ? st->color : st->bc[2];
    int32_t c3 = st->bc[3] < 0 ? st->color : st->bc[3];
    it[1].x = bx; it[1].y = y; it[1].w = bw; it[1].h = t; it[1].color = (t && vis) ? c0 : -1;
    it[2].x = bx + bw - r; it[2].y = y; it[2].w = r; it[2].h = h; it[2].color = (r && vis) ? c1 : -1;
    it[3].x = bx; it[3].y = y + h - b; it[3].w = bw; it[3].h = b; it[3].color = (b && vis) ? c2 : -1;
    it[4].x = bx; it[4].y = y; it[4].w = l; it[4].h = h; it[4].color = (l && vis) ? c3 : -1;
    n->bx = bx; n->by = y; n->bw_ = bw; n->bh_ = h;
}

static void reserve_box(wnode *n) {
    const wstyle *st = &n->st;
    int need = st->bg >= 0 || st->bw[0] || st->bw[1] || st->bw[2] || st->bw[3] || (n->flags & WNF_HASH);
    n->box_item = -1;
    if (!need) return;
    int first = add_item(WI_RECT, 0, 0, 0, 0, -1, n);
    for (int i = 0; i < 4; i++) add_item(WI_RECT, 0, 0, 0, 0, -1, n);
    n->box_item = first;
}

static int is_blank(const char *s) { for (; *s; s++) if (!w_isspace(*s)) return 0; return 1; }

static int block_level(const wnode *c) {
    if (c->kind != 0) return 0;
    switch (c->st.display) {
    case D_BLOCK: case D_LIST_ITEM: case D_FLEX: case D_GRID: case D_TABLE:
    case D_TABLE_ROW: case D_TABLE_CELL: case D_TABLE_GROUP: return 1;
    }
    return 0;
}

static int is_replaced(const wnode *n) {
    return n->tag == TAG_IMG || n->tag == TAG_INPUT || n->tag == TAG_TEXTAREA || n->tag == TAG_SELECT;
}

static const char *input_type(const wnode *n) {
    const char *t = dom_attr(n, "type");
    return t ? t : "text";
}

static int input_is_check(const wnode *n) {
    if (n->tag != TAG_INPUT) return 0;
    const char *t = input_type(n);
    return w_ieq(t, "checkbox") || w_ieq(t, "radio");
}

static int input_is_button(const wnode *n) {
    if (n->tag != TAG_INPUT) return 0;
    const char *t = input_type(n);
    return w_ieq(t, "submit") || w_ieq(t, "button") || w_ieq(t, "reset");
}

static const char *input_value(const wnode *n) {
    const char *v = dom_attr(n, "value");
    return v ? v : "";
}

static const wnode *select_current(const wnode *sel) {
    const wnode *first = 0, *chosen = 0;
    for (const wnode *c = sel->first; c; c = c->next)
        if (c->kind == 0 && c->tag == TAG_OPTION) {
            if (!first) first = c;
            if (dom_attr(c, "selected")) chosen = c;
        }
    return chosen ? chosen : first;
}

static int nat_text(const char *s, int px, int pre) {
    int cw = web_cell_w(px), best = 0, cur = 0;
    if (pre) {
        for (; *s; s++) { if (*s == '\n') { best = imax(best, cur); cur = 0; } else cur += *s == '\t' ? 4 : 1; }
        return imax(best, cur) * cw;
    }
    int in_space = 0, n = 0;
    for (; *s; s++) {
        if (w_isspace(*s)) { in_space = 1; continue; }
        if (in_space && n) cur++;
        in_space = 0; cur++; n++;
    }
    return cur * cw;
}

static int nat_total(wnode *c, int depth);

static int nat_content(wnode *n, int depth) {
    if (depth > 14) return 0;
    const wstyle *st = &n->st;
    if (n->tag == TAG_IMG) {
        if (st->width >= 0) return st->width;
        const char *w = dom_attr(n, "width");
        if (w && w_atoi(w, 0) > 0) return w_atoi(w, 0);
        if (n->img) return n->img_w;
        const char *alt = dom_attr(n, "alt");
        return (alt ? w_len(alt) : 0) * 8 + 16;
    }
    if (n->tag == TAG_INPUT) {
        if (input_is_check(n)) return 13;
        if (input_is_button(n)) return w_len(input_value(n)) * web_cell_w(st->font_px);
        const char *sz = dom_attr(n, "size");
        return (sz && w_atoi(sz, 0) > 0 ? w_atoi(sz, 0) : 20) * web_cell_w(st->font_px);
    }
    if (n->tag == TAG_TEXTAREA) {
        const char *c = dom_attr(n, "cols");
        return (c && w_atoi(c, 0) > 0 ? w_atoi(c, 0) : 30) * web_cell_w(st->font_px);
    }
    if (n->tag == TAG_SELECT) {
        int mx = 4;
        for (wnode *c = n->first; c; c = c->next) if (c->kind == 0 && c->tag == TAG_OPTION) {
            char t[64]; dom_text_content(c, t, sizeof t);
            mx = imax(mx, w_len(t));
        }
        return (mx + 3) * web_cell_w(st->font_px);
    }
    int best = 0, cur = 0;
    int row = ((st->display == D_FLEX || st->inline_layout==1) && !st->flex_dir) || st->display == D_TABLE_ROW;
    int gaps = 0;
    for (wnode *c = n->first; c; c = c->next) {
        if (c->kind == 1) {
            cur += nat_text(c->text, st->font_px, st->ws_pre);
            continue;
        }
        if (c->st.display == D_NONE) continue;
        if (c->tag == TAG_BR) { best = imax(best, cur); cur = 0; continue; }
        if (st->display == D_TABLE || c->st.display == D_TABLE_GROUP) { best = imax(best, nat_content(c, depth + 1)); continue; }
        int w = nat_total(c, depth + 1);
        if (row) { cur += w; gaps++; }
        else if (block_level(c)) { best = imax(best, cur); cur = 0; best = imax(best, w); }
        else cur += w;
    }
    if (row && (st->display == D_FLEX || st->inline_layout==1) && gaps > 1) cur += st->gap * (gaps - 1);
    return imax(best, cur);
}

static int nat_total(wnode *c, int depth) {
    const wstyle *st = &c->st;
    int ml = st->ml == W_AUTO ? 0 : st->ml, mr = st->mr == W_AUTO ? 0 : st->mr;
    int extra = st->pl + st->pr + st->bw[1] + st->bw[3];
    if (st->width >= 0) return ml + mr + (st->box_border ? st->width : st->width + extra);
    return ml + mr + nat_content(c, depth) + extra;
}

int lay_nat_w(wpage *pg, wnode *n) { (void)pg; const wstyle *st = &n->st; return nat_content(n, 0) + st->pl + st->pr + st->bw[1] + st->bw[3]; }

typedef struct {
    uint8_t kind;
    uint8_t lead;
    wnode  *el;
    const char *s;
    int     len;
    int     w, h;
    int     is, ie;
    int32_t bg;
    int     bgh;
} frag_t;

static frag_t frags[FRAG_MAX];
static int frag_top;

typedef struct {
    int x0, w;
    int y;
    int cw;
    int lh;
    int fbase;
    int align;
    int pend_space;
    int started;
    int ystart;
    wnode *blk;
} IL;

static IL *il;

static void emit_text_run(wnode *el, const char *buf, int len, int x, int y) {
    const wstyle *st = &el->st;
    if (!st->visible || len <= 0) return;
    int gh = glyph_h(st->font_px);
    int cwid = web_cell_w(st->font_px);
    int it = add_item(WI_TEXT, x, y, len * cwid, gh, st->color, el);
    witem *w = &P->items[it];
    w->text = buf; w->len = len; w->bold = st->bold; w->ul = (uint8_t)(st->underline | (st->strike << 1)); w->px = (uint8_t)st->font_px;
}

static void il_flush(int blank_h) {
    int n = frag_top - il->fbase;
    if (n <= 0) {
        if (blank_h > 0) il->y += blank_h;
        il->cw = 0; il->lh = 0; il->started = 0;
        return;
    }
    frag_t *f = &frags[il->fbase];
    int used = 0;
    for (int i = 0; i < n; i++) used += f[i].w;
    int off = 0;
    if (il->align == 1) off = (il->w - used) / 2; else if (il->align == 2) off = il->w - used;
    if (off < 0) off = 0;
    int x = il->x0 + off;
    int lh = il->lh;
    for (int i = 0; i < n; ) {
        frag_t *fr = &f[i];
        if (fr->kind == 0) {
            int j = i, total = 0;
            while (j < n && f[j].kind == 0 && f[j].el == fr->el) { total += f[j].len + f[j].lead; j++; }
            char *buf = (char *)wa_alloc(&P->lay, (uint32_t)total + 1);
            int rx = x;
            if (buf) {
                int o = 0;
                const wstyle *st = &fr->el->st;
                for (int k = i; k < j; k++) {
                    if (f[k].lead) buf[o++] = ' ';
                    for (int q = 0; q < f[k].len; q++) {
                        int c = (unsigned char)f[k].s[q];
                        buf[o++] = (char)(st->text_transform == 1 ? w_uc(c) : st->text_transform == 2 ? w_lc(c) : c);
                    }
                }
                buf[o] = 0;
                int gh = glyph_h(st->font_px);
                int rw = 0;
                for (int k = i; k < j; k++) rw += f[k].w;
                if (st->bg >= 0 && st->display == D_INLINE && st->visible)
                    add_item(WI_RECT, rx, il->y + (lh - gh) / 2 - st->pt, rw, gh + st->pt + st->pb, st->bg, fr->el);
                emit_text_run(fr->el, buf, o, rx, il->y + (lh - gh) / 2);
            }
            for (int k = i; k < j; k++) x += f[k].w;
            i = j;
        } else if (fr->kind == 1) {
            if (fr->bg >= 0 && fr->el->st.visible) {
                int gh = glyph_h(fr->el->st.font_px);
                add_item(WI_RECT, x, il->y + (lh - gh) / 2 - fr->el->st.pt, fr->w, gh + fr->el->st.pt + fr->el->st.pb, fr->bg, fr->el);
            }
            x += fr->w; i++;
        } else {
            int dy = il->y + (lh - fr->h) / 2 + (fr->el->st.mt == W_AUTO ? 0 : fr->el->st.mt);
            move_box(fr->el,fr->is,fr->ie,x,dy);
            x += fr->w; i++;
        }
    }
    il->y += lh;
    frag_top = il->fbase;
    il->cw = 0; il->lh = 0; il->pend_space = 0; il->started = 0;
}

static frag_t *il_new_frag(void) {
    if (frag_top >= FRAG_MAX) il_flush(0);
    frag_t *f = &frags[frag_top++];
    f->kind = 0; f->lead = 0; f->el = 0; f->s = 0; f->len = 0; f->w = f->h = 0; f->is = f->ie = 0; f->bg = -1; f->bgh = 0;
    return f;
}

static void il_spacer(wnode *el, int w, int32_t bg) {
    if (w <= 0) return;
    if (il->cw + w > il->w && il->cw > 0) il_flush(0);
    frag_t *f = il_new_frag();
    f->kind = 1; f->el = el; f->w = w; f->bg = bg;
    il->cw += w; il->started = 1;
    il->lh = imax(il->lh, line_of(&el->st));
}

static void il_word(wnode *el, const char *s, int len) {
    const wstyle *st = &el->st;
    int cwid = web_cell_w(st->font_px);
    int lh = line_of(st);
    int sp = (il->pend_space && il->cw > 0) ? cwid : 0;
    il->pend_space = 0;
    while (len > 0) {
        int room = il->w - il->cw - sp;
        int maxc = room / cwid;
        if (len <= maxc) {
            frag_t *f = il_new_frag();
            f->kind = 0; f->el = el; f->s = s; f->len = len; f->lead = sp ? 1 : 0; f->w = len * cwid + sp;
            il->cw += f->w; il->lh = imax(il->lh, lh); il->started = 1;
            return;
        }
        if (il->cw > 0) { il_flush(0); sp = 0; continue; }
        int take = imax(1, il->w / cwid);
        if (take > len) take = len;
        frag_t *f = il_new_frag();
        f->kind = 0; f->el = el; f->s = s; f->len = take; f->lead = 0; f->w = take * cwid;
        il->cw += f->w; il->lh = imax(il->lh, lh); il->started = 1;
        s += take; len -= take; sp = 0;
        il_flush(0);
    }
}

static void il_text(wnode *tn, wnode *el) {
    const char *s = tn->text;
    const wstyle *st = &el->st;
    if (!st->ws_pre) {
        int i = 0;
        while (s[i]) {
            if (w_isspace(s[i])) { il->pend_space = 1; i++; continue; }
            int a = i;
            while (s[i] && !w_isspace(s[i])) i++;
            il_word(el, s + a, i - a);
        }
        return;
    }
    if (s[0] == '\n' && tn->parent && tn == tn->parent->first) s++;
    int i = 0;
    while (1) {
        int a = i;
        while (s[i] && s[i] != '\n') i++;
        int len = i - a, cols = 0;
        for (int k = 0; k < len; k++) cols += s[a + k] == '\t' ? 4 : 1;
        char *buf = (char *)wa_alloc(&P->lay, (uint32_t)cols + 1);
        if (buf) {
            int o = 0;
            for (int k = 0; k < len; k++) {
                if (s[a + k] == '\t') { do buf[o++] = ' '; while (o % 4); }
                else if (s[a + k] != '\r') buf[o++] = s[a + k];
            }
            buf[o] = 0;
            if (o > 0) {
                frag_t *f = il_new_frag();
                f->kind = 0; f->el = el; f->s = buf; f->len = o; f->lead = 0; f->w = o * web_cell_w(st->font_px);
                il->cw += f->w; il->lh = imax(il->lh, line_of(st)); il->started = 1;
            }
        }
        if (!s[i]) break;
        if (il->started) il_flush(0); else il_flush(line_of(st));
        i++;
        if (!s[i]) break;
    }
}

static int lay_box(wnode *n, int x, int y, int cbw, int force_w);
static void lay_abs(wnode *cb, int cbx, int cby, int cbw, int cbh);

static void il_atom(wnode *el) {
    const wstyle *st = &el->st;
    int ml = st->ml == W_AUTO ? 0 : st->ml, mr = st->mr == W_AUTO ? 0 : st->mr;
    int mt = st->mt == W_AUTO ? 0 : st->mt, mb = st->mb == W_AUTO ? 0 : st->mb;
    int extra = st->pl + st->pr + st->bw[1] + st->bw[3];
    int bwid;
    if (st->width >= 0) bwid = st->box_border ? st->width : st->width + extra;
    else if (st->width_pct >= 0) bwid = il->w * st->width_pct / 100;
    else bwid = nat_content(el, 0) + extra;
    if (st->maxw >= 0) { int lim = st->box_border ? st->maxw : st->maxw + extra; if (bwid > lim) bwid = lim; }
    if (bwid > il->w - ml - mr && el->tag != TAG_IMG) bwid = imax(extra, il->w - ml - mr);
    if (bwid > il->w - ml - mr && el->tag == TAG_IMG) bwid = imax(16, il->w - ml - mr);
    int sp = (il->pend_space && il->cw > 0) ? web_cell_w(el->parent ? el->parent->st.font_px : 16) : 0;
    il->pend_space = 0;
    if (il->cw > 0 && il->cw + sp + bwid + ml + mr > il->w) { il_flush(0); sp = 0; }
    int start = P->nitems;
    int saved_top = frag_top;
    (void)saved_top;
    int h = lay_box(el, 0, 0, il->w, bwid);
    frag_t *f = il_new_frag();
    f->kind = 2; f->el = el; f->is = start; f->ie = P->nitems;
    f->w = el->bw_ + ml + mr + sp; f->h = h + mt + mb;
    if (sp) move_box(el,start,P->nitems,sp,0);
    il->cw += f->w; il->lh = imax(il->lh, f->h); il->started = 1;
}

static void il_walk(wnode *n, int depth);

static void il_elem(wnode *c, int depth) {
    const wstyle *st = &c->st;
    if (st->display == D_NONE) return;
    if (c->tag == TAG_BR) {
        if (il->started) il_flush(0); else il_flush(line_of(&c->st));
        return;
    }
    if (st->display == D_INLINE_BLOCK || is_replaced(c) || c->tag == TAG_BUTTON) { il_atom(c); return; }
    c->ly = il->y;
    int ml = st->ml == W_AUTO ? 0 : st->ml, mr = st->mr == W_AUTO ? 0 : st->mr;
    int lpad = st->pl + st->bw[3], rpad = st->pr + st->bw[1];
    if (ml) il_spacer(c, ml, -1);
    if (lpad) il_spacer(c, lpad, st->bg);
    il_walk(c, depth + 1);
    if (rpad) il_spacer(c, rpad, st->bg);
    if (mr) il_spacer(c, mr, -1);
}

static void il_walk(wnode *n, int depth) {
    if (depth > MAX_DEPTH) return;
    for (wnode *c = n->first; c; c = c->next) {
        if (c->kind == 1) il_text(c, n);
        else il_elem(c, depth);
    }
}

static int group_has_content(wnode *c) {
    for (; c; c = c->next) {
        if (c->kind == 1) { if (!is_blank(c->text)) return 1; continue; }
        if (c->st.display == D_NONE) continue;
        if (block_level(c)) return 0;
        return 1;
    }
    return 0;
}

static int lay_inline_group(wnode *blk, wnode **pc, int x0, int y, int w) {
    IL st;
    IL *saved = il;
    st.x0 = x0; st.w = w < 8 ? 8 : w; st.y = y; st.cw = 0; st.lh = 0; st.fbase = frag_top;
    st.align = blk->st.align; st.pend_space = 0; st.started = 0; st.ystart = y; st.blk = blk;
    il = &st;
    wnode *c = *pc;
    while (c && !block_level(c)) {
        if (c->kind == 1) il_text(c, blk);
        else il_elem(c, 0);
        c = c->next;
    }
    il_flush(0);
    *pc = c;
    il = saved;
    frag_top = st.fbase;
    return st.y - y;
}

static int mval(int v) { return v == W_AUTO ? 0 : v; }

static void list_marker(wnode *li, int cx, int cy) {
    const wstyle *st = &li->st;
    if (st->list_style == 2) return;
    int lh = line_of(st);
    if (st->list_style == 0) {
        int sz = st->font_px >= 24 ? 8 : 6;
        add_item(WI_RECT, cx - 12 - sz / 2, cy + lh / 2 - sz / 2, sz, sz, st->color, li);
        return;
    }
    int idx = 1;
    const char *start = li->parent ? dom_attr(li->parent, "start") : 0;
    if (start) idx = w_atoi(start, 0);
    for (wnode *p = li->prev; p; p = p->prev) if (p->kind == 0 && p->st.display == D_LIST_ITEM) idx++;
    char *buf = (char *)wa_alloc(&P->lay, 16);
    if (!buf) return;
    int l = w_itoa(idx, buf);
    buf[l++] = '.'; buf[l] = 0;
    int cwid = web_cell_w(st->font_px);
    emit_text_run(li, buf, l, cx - 6 - l * cwid, cy + (lh - glyph_h(st->font_px)) / 2);
}

static int lay_flow(wnode *n, int cx, int cy, int cw, int collapsible) {
    int y = cy, pend = 0;
    int first = 1;
    (void)first;
    wnode *c = n->first;
    while (c) {
        if (c->kind == 0 && c->st.display == D_NONE) {
            if (c->st.pos >= 2 && c->st.abs_disp) { c->bx = cx; c->by = y + pend; }
            c = c->next; continue;
        }
        if (!block_level(c)) {
            if (!group_has_content(c)) {
                while (c && !block_level(c)) c = c->next;
                continue;
            }
            y += pend; pend = 0;
            int h = lay_inline_group(n, &c, cx, y, cw);
            y += h;
            continue;
        }
        int mt = mval(c->st.mt);
        int gap = (pend >= 0 && mt >= 0) ? imax(pend, mt) : pend + mt;
        y += gap;
        int h = lay_box(c, cx, y, cw, -1);
        y += h;
        int mb = mval(c->st.mb);
        pend = (g_trail >= 0 && mb >= 0) ? imax(mb, g_trail) : mb + g_trail;
        c = c->next;
    }
    int ch = y - cy;
    if (collapsible) { g_trail = pend; }
    else { ch += pend; g_trail = 0; }
    return ch;
}

static void patch_stretch(wnode *c, int bh) {
    if (c->box_item >= 0) patch_box(c, c->bx, c->by, c->bw_, bh);
    c->bh_ = bh;
}

#define FLEX_LINE 24

static int lay_flex(wnode *n, int cx, int cy, int cw) {
    const wstyle *st = &n->st;
    int grid = st->display == D_GRID || st->inline_layout==2;
    int cols=st->grid_cols>0?st->grid_cols:1;
    int col = !grid && st->flex_dir;
    int target=inner_target_h(st);
    int direct_text=0,children=0;
    for(wnode *q=n->first;q;q=q->next){
        if(q->kind==1){if(!is_blank(q->text))direct_text=1;}
        else if(q->st.display!=D_NONE)children++;
    }
    if(direct_text){
        /* Preserve anonymous text. Mixed text/element flex uses flow fallback
           rather than dropping text; a text-only container can be centered. */
        int from=P->nitems,oldalign=n->st.align;
        int a=grid?st->justify_items:col?st->align_items:st->justify;
        if(a==1||a==2)n->st.align=(uint8_t)a;
        int h=lay_flow(n,cx,cy,cw,0);
        n->st.align=(uint8_t)oldalign;
        int dy=align_offset(grid?st->align_items:col?st->justify:st->align_items,target-h);
        if(dy)translate(from,P->nitems,0,dy);
        if(dy)for(wnode *q=n->first;q;q=q->next)if(q->kind==0&&q->st.display!=D_NONE)move_subtree(q,0,dy);
        return imax(h,target);
    }
    int gap = st->gap, row_gap=st->row_gap;
    wnode *it[FLEX_LINE];
    int w[FLEX_LINE], base[FLEX_LINE], grow[FLEX_LINE];
    int y = cy;
    wnode *c = n->first;
    int first_line = 1;
    if (col) {
        int pend = 0, any = 0, from=P->nitems;
        for (; c; c = c->next) {
            if (c->kind == 1 || c->st.display == D_NONE) continue;
            if (any) y += row_gap;
            int mt = mval(c->st.mt);
            y += imax(pend, mt) * (any ? 1 : 0) + (any ? 0 : mt);
            int fw = -1;
            if(st->align_items!=0 && c->st.width<0 && c->st.width_pct<0)
                fw=imax(0,imin(nat_total(c,0)-mval(c->st.ml)-mval(c->st.mr),cw-mval(c->st.ml)-mval(c->st.mr)));
            int start=P->nitems;
            int h=lay_box(c,cx,y,cw,fw);
            int extra=cw-c->bw_-mval(c->st.ml)-mval(c->st.mr);
            if(c->st.ml!=W_AUTO && c->st.mr!=W_AUTO){
                int off=align_offset(st->align_items,extra);
                move_box(c,start,P->nitems,off,0);
            }
            y += h; pend = mval(c->st.mb); any = 1;
        }
        int h=y-cy+pend,off=align_offset(st->justify,target-h);
        if(off){
            translate(from,P->nitems,0,off);
            for(wnode *q=n->first;q;q=q->next)if(q->kind==0&&q->st.display!=D_NONE)move_subtree(q,0,off);
        }
        return imax(h,target);
    }
    while (c) {
        int cnt = 0, sumw = 0;
        while (c && cnt < FLEX_LINE) {
            if (c->kind == 1 || c->st.display == D_NONE) { c = c->next; continue; }
            int b;
            if (grid) b = (cw - gap * (cols - 1)) / cols - mval(c->st.ml) - mval(c->st.mr);
            else if (c->st.flex_basis >= 0 || c->st.flex_basis_pct >= 0) { b=c->st.flex_basis_pct>=0?cw*c->st.flex_basis_pct/100:c->st.flex_basis; if(!c->st.box_border)b+=c->st.pl+c->st.pr+c->st.bw[1]+c->st.bw[3]; }
            else if (c->st.width >= 0) b = c->st.box_border ? c->st.width : c->st.width + c->st.pl + c->st.pr + c->st.bw[1] + c->st.bw[3];
            else if (c->st.width_pct >= 0) b = cw * c->st.width_pct / 100;
            else b = nat_total(c, 0) - mval(c->st.ml) - mval(c->st.mr);
            int outer = b + mval(c->st.ml) + mval(c->st.mr);
            int need = sumw + outer + (cnt ? gap : 0);
            if (cnt && ((st->flex_wrap && need > cw) || (grid && cnt >= cols))) break;
            it[cnt] = c; base[cnt] = b; grow[cnt] = grid ? 0 : c->st.flex_grow; w[cnt] = b;
            sumw = need; cnt++;
            c = c->next;
        }
        if (cnt == 0) break;
        if (!first_line) y += row_gap;
        first_line = 0;
        int free_ = cw - sumw, totgrow = 0; int64_t totbase=0;
        for (int i = 0; i < cnt; i++) { totgrow += grow[i]; totbase += (int64_t)base[i]*it[i]->st.flex_shrink; }
        if (free_ > 0 && totgrow > 0) {
            int given = 0;
            for (int i = 0; i < cnt; i++) { int d = (int)((int64_t)free_ * grow[i] / totgrow); w[i] = base[i] + d; given += d; }
            for (int i = cnt - 1; i >= 0; i--) if (grow[i]) { w[i] += free_ - given; break; }
            free_ = 0;
        } else if (free_ < 0 && totbase > 0 && !grid) {
            for (int i = 0; i < cnt; i++) {
                w[i] = base[i] + (int)((int64_t)free_ * base[i] * it[i]->st.flex_shrink / totbase);
                if (w[i] < 0) w[i] = 0;
                int extra = it[i]->st.pl + it[i]->st.pr + it[i]->st.bw[1] + it[i]->st.bw[3];
                if (w[i] < extra) w[i] = extra;
            }
            free_ = 0;
        }
        int off = 0, between = gap;
        if (free_ > 0 && !grid) {
            switch (st->justify) {
            case 1: off = free_ / 2; break;
            case 2: off = free_; break;
            case 3: if (cnt > 1) between = gap + free_ / (cnt - 1); break;
            case 4: off = free_ / (2 * cnt); between = gap + free_ / cnt; break;
            case 5: off=free_/(cnt+1);between=gap+off;break;
            }
        }
        int x = cx + off, rowh = 0;
        int single_line=(!grid && !st->flex_wrap && !c && first_line==0 && y==cy) || (grid && children<=cols && y==cy);
        int st_i[FLEX_LINE], en_i[FLEX_LINE], hh[FLEX_LINE], bx[FLEX_LINE];
        for (int i = 0; i < cnt; i++) {
            int mt = mval(it[i]->st.mt), mb = mval(it[i]->st.mb);
            st_i[i] = P->nitems;
            bx[i] = x;
            int fw=w[i],xoff=0;
            if(grid && st->justify_items){
                int nat=it[i]->st.width_pct>=0 ? fw*it[i]->st.width_pct/100 : nat_total(it[i],0)-mval(it[i]->st.ml)-mval(it[i]->st.mr);
                fw=imax(0,imin(fw,nat)); xoff=align_offset(st->justify_items,w[i]-fw);
            }
            int h = lay_box(it[i], x+xoff, y + mt, cw, fw);
            en_i[i] = P->nitems;
            hh[i] = h + mt + mb;
            rowh = imax(rowh, hh[i]);
            x += w[i] + mval(it[i]->st.ml) + mval(it[i]->st.mr) + between;
        }
        if(single_line && target>rowh)rowh=target;
        for(int i=0;i<cnt;i++){
            int ai=st->align_items;
            if(ai==0 && it[i]->st.height<0 && it[i]->st.height_pct<0){
                if(rowh>hh[i])patch_stretch(it[i],it[i]->bh_+rowh-hh[i]);
            }else{
                int off=align_offset(ai,rowh-hh[i]);
                move_box(it[i],st_i[i],en_i[i],0,off);
            }
        }
        y += rowh;
    }
    return y - cy;
}

static int lay_table(wnode *n, int cx, int cy, int cw) {
    wnode *rows[64]; int nrows = 0;
    for (wnode *c = n->first; c && nrows < 64; c = c->next) {
        if (c->kind != 0 || c->st.display == D_NONE) continue;
        if (c->st.display == D_TABLE_ROW) rows[nrows++] = c;
        else if (c->st.display == D_TABLE_GROUP)
            for (wnode *r = c->first; r && nrows < 64; r = r->next)
                if (r->kind == 0 && r->st.display == D_TABLE_ROW) rows[nrows++] = r;
    }
    int ncols = 0;
    for (int r = 0; r < nrows; r++) {
        int k = 0;
        for (wnode *c = rows[r]->first; c; c = c->next) if (c->kind == 0 && c->st.display == D_TABLE_CELL) {
            const char *cs = dom_attr(c, "colspan"); k += cs && w_atoi(cs, 0) > 0 ? w_atoi(cs, 0) : 1;
        }
        ncols = imax(ncols, k);
    }
    if (ncols == 0) return 0;
    if (ncols > 24) ncols = 24;
    int cwid[24], mn[24];
    for (int i = 0; i < ncols; i++) cwid[i] = 0, mn[i] = 0;
    for (int r = 0; r < nrows; r++) {
        int col = 0;
        for (wnode *c = rows[r]->first; c && col < ncols; c = c->next) {
            if (c->kind != 0 || c->st.display != D_TABLE_CELL) continue;
            const char *cs = dom_attr(c, "colspan"); int span = cs && w_atoi(cs, 0) > 0 ? w_atoi(cs, 0) : 1;
            if (col + span > ncols) span = ncols - col;
            int nw = nat_content(c, 0) + c->st.pl + c->st.pr + c->st.bw[1] + c->st.bw[3];
            if (c->st.width >= 0) nw = imax(nw, c->st.box_border ? c->st.width : c->st.width + c->st.pl + c->st.pr + c->st.bw[1] + c->st.bw[3]);
            if (span == 1) cwid[col] = imax(cwid[col], nw);
            else { int have = 0; for (int k = 0; k < span; k++) have += cwid[col + k]; if (have < nw) for (int k = 0; k < span; k++) cwid[col + k] += (nw - have) / span + 1; }
            col += span;
        }
    }
    int sp = n->st.collapse ? 0 : 2;
    int avail = cw - sp * (ncols + 1);
    int total = 0;
    for (int i = 0; i < ncols; i++) total += cwid[i];
    int target = total;
    if (n->st.width >= 0 || n->st.width_pct >= 0) target = avail;
    if (total > avail) target = avail;
    if (target != total && total > 0) {
        int acc = 0;
        for (int i = 0; i < ncols; i++) {
            cwid[i] = cwid[i] * target / total;
            if (cwid[i] < 16) cwid[i] = 16;
            acc += cwid[i];
        }
        if (target > acc) cwid[ncols - 1] += target - acc;
    }
    (void)mn;
    int y = cy + sp;
    for (int r = 0; r < nrows; r++) {
        wnode *row = rows[r];
        int rowitem = -1;
        if (row->st.bg >= 0) rowitem = add_item(WI_RECT, cx, y, cw, 0, row->st.bg, row);
        int x = cx + sp, rowh = 0, col = 0;
        wnode *cells[24]; int cst[24], cen[24], ch_[24], cwx[24]; int nc = 0;
        for (wnode *c = row->first; c && col < ncols && nc < 24; c = c->next) {
            if (c->kind != 0 || c->st.display != D_TABLE_CELL) continue;
            const char *cs = dom_attr(c, "colspan"); int span = cs && w_atoi(cs, 0) > 0 ? w_atoi(cs, 0) : 1;
            if (col + span > ncols) span = ncols - col;
            int wsum = 0; for (int k = 0; k < span; k++) wsum += cwid[col + k];
            wsum += sp * (span - 1);
            int sv0 = c->st.bw[0], sv3 = c->st.bw[3];
            if (n->st.collapse) { if (r > 0) c->st.bw[0] = 0; if (col > 0) c->st.bw[3] = 0; }
            cst[nc] = P->nitems;
            int h = lay_box(c, x, y, wsum, wsum);
            cen[nc] = P->nitems;
            c->st.bw[0] = (int16_t)sv0; c->st.bw[3] = (int16_t)sv3;
            cells[nc] = c; ch_[nc] = h; cwx[nc] = x;
            rowh = imax(rowh, h);
            nc++;
            x += wsum + sp; col += span;
        }
        for (int i = 0; i < nc; i++) {
            wnode *c = cells[i];
            int content_from = c->box_item >= 0 ? c->box_item + 5 : cst[i];
            if (rowh > ch_[i]) {
                patch_stretch(c, rowh);
                int valign = 1;
                const char *va = dom_attr(c, "valign");
                if (va && (w_ieq(va, "top"))) valign = 0;
                if (valign) translate(content_from, cen[i], 0, (rowh - ch_[i]) / 2);
            }
        }
        if (rowitem >= 0) { P->items[rowitem].h = rowh; P->items[rowitem].w = (x - cx); }
        y += rowh + sp;
        if (n->st.collapse) y -= sp;
    }
    return y - cy;
}

static int lay_replaced(wnode *n, int cx, int cy, int cw) {
    const wstyle *st = &n->st;
    int px = st->font_px, lh = line_of(st), gh = glyph_h(px), cwid = web_cell_w(px);
    if (n->tag == TAG_IMG) {
        int iw = n->img ? n->img_w : 0, ih = n->img ? n->img_h : 0;
        int h;
        if (st->height >= 0) h = st->height;
        else {
            const char *ha = dom_attr(n, "height");
            if (n->img && iw > 0) h = ih * cw / iw;
            else if (ha && w_atoi(ha, 0) > 0) h = w_atoi(ha, 0);
            else h = 24;
            if (n->img && iw > 0 && cw == iw) h = ih;
        }
        if (n->img) {
            int it = add_item(WI_IMG, cx, cy, cw, h, 0, n);
            P->items[it].img = n->img; P->items[it].iw = iw; P->items[it].ih = ih;
        } else {
            add_item(WI_RECT, cx, cy, cw, h, 0xE8E8E8, n);
            add_item(WI_RECT, cx, cy, cw, 1, 0xA0A0A0, 0); add_item(WI_RECT, cx, cy + h - 1, cw, 1, 0xA0A0A0, 0);
            add_item(WI_RECT, cx, cy, 1, h, 0xA0A0A0, 0); add_item(WI_RECT, cx + cw - 1, cy, 1, h, 0xA0A0A0, 0);
            const char *alt = dom_attr(n, "alt");
            if (alt && alt[0] && h >= 18) {
                int ml = cw / cwid; if (ml > w_len(alt)) ml = w_len(alt);
                if (ml > 0) emit_text_run(n, alt, ml, cx + 4, cy + (h - gh) / 2 > cy ? cy + 3 : cy);
            }
        }
        return h;
    }
    if (input_is_check(n)) {
        int sz = 13;
        add_item(WI_RECT, cx, cy, sz, sz, 0x767676, n);
        add_item(WI_RECT, cx + 1, cy + 1, sz - 2, sz - 2, 0xFFFFFF, n);
        if (dom_attr(n, "checked")) {
            int radio = w_ieq(input_type(n), "radio");
            if (radio) add_item(WI_RECT, cx + 4, cy + 4, 5, 5, 0x1A73E8, n);
            else {
                add_item(WI_RECT, cx + 3, cy + 6, 2, 3, 0x1A73E8, n);
                add_item(WI_RECT, cx + 5, cy + 8, 2, 2, 0x1A73E8, n);
                add_item(WI_RECT, cx + 7, cy + 4, 2, 5, 0x1A73E8, n);
                add_item(WI_RECT, cx + 9, cy + 3, 1, 2, 0x1A73E8, n);
            }
        }
        return sz;
    }
    if (n->tag == TAG_SELECT) {
        const wnode *cur = select_current(n);
        char t[96]; t[0] = 0;
        if (cur) dom_text_content(cur, t, sizeof t);
        int maxc = cw / cwid - 2; if (maxc < 1) maxc = 1;
        int l = w_len(t); if (l > maxc) l = maxc;
        char *buf = (char *)wa_alloc(&P->lay, (uint32_t)l + 1);
        if (buf) { for (int i = 0; i < l; i++) buf[i] = t[i]; buf[l] = 0; emit_text_run(n, buf, l, cx, cy + (lh - gh) / 2); }
        char *ar = (char *)wa_alloc(&P->lay, 2);
        if (ar) { ar[0] = 'v'; emit_text_run(n, ar, 1, cx + cw - cwid, cy + (lh - gh) / 2); }
        return lh;
    }
    const char *val;
    char tmp[1]; tmp[0] = 0; (void)tmp;
    int multi = n->tag == TAG_TEXTAREA;
    if (multi) { val = dom_attr(n, "value"); if (!val) val = ""; }
    else val = input_value(n);
    int isbtn = input_is_button(n);
    int pw = !multi && w_ieq(input_type(n), "password");
    if (multi) {
        const char *r = dom_attr(n, "rows");
        int rows = r && w_atoi(r, 0) > 0 ? w_atoi(r, 0) : 3;
        int maxc = cw / cwid; if (maxc < 1) maxc = 1;
        int i = 0, ln = 0, lastx = 0, lasty = 0, caret_off=0;
        int caret = n->caret;
        if (caret > w_len(val)) caret = w_len(val);
        for (;;) {
            int a = i;
            while (val[i] && val[i] != '\n') i++;
            int l = i - a;
            if (ln < rows) {
                int show = l > maxc ? maxc : l;
                char *buf = (char *)wa_alloc(&P->lay, (uint32_t)show + 1);
                if (buf) { for (int k = 0; k < show; k++) buf[k] = val[a + k]; buf[show] = 0; if (show) emit_text_run(n, buf, show, cx+align_offset(st->align,cw-show*cwid), cy + ln * lh + (lh - gh) / 2); }
            }
            if (caret >= a && caret <= i) { lastx = (caret - a) > maxc ? maxc : caret - a; lasty = ln; caret_off=align_offset(st->align,cw-imin(l,maxc)*cwid); }
            ln++;
            if (!val[i]) break;
            i++;
        }
        if (lasty >= rows) lasty = rows - 1;
        int ci = add_item(WI_CARET, cx + caret_off + lastx * cwid, cy + lasty * lh + (lh - gh) / 2, 1, gh, st->color, n);
        (void)ci;
        return rows * lh;
    }
    const char *show = val;
    int l = w_len(show);
    if (isbtn && !l) { show = w_ieq(input_type(n), "reset") ? "Reset" : "Submit"; l = w_len(show); }
    int maxc = cw / cwid; if (maxc < 1) maxc = 1;
    int start = 0;
    if (!isbtn && n->caret > maxc - 1) start = n->caret - (maxc - 1);
    if (start > l) start = l;
    int vis = l - start; if (vis > maxc) vis = maxc;
    int32_t color = st->color;
    const char *ph = dom_attr(n, "placeholder");
    if (!isbtn && l == 0 && ph && n != P->focus) { show = ph; l = w_len(ph); vis = l > maxc ? maxc : l; start = 0; color = 0x888888; }
    char *buf = (char *)wa_alloc(&P->lay, (uint32_t)vis + 1);
    if (buf) {
        for (int i = 0; i < vis; i++) buf[i] = pw ? '*' : show[start + i];
        buf[vis] = 0;
        int tx = cx + align_offset(st->align,cw-vis*cwid);
        if (vis) {
            int ti = add_item(WI_TEXT, tx, cy + (lh - gh) / 2, vis * cwid, gh, color, n);
            witem *w = &P->items[ti]; w->text = buf; w->len = vis; w->px = (uint8_t)px; w->bold = st->bold;
        }
    }
    if (!isbtn) {
        int cp = n->caret; if (cp > l) cp = l;
        add_item(WI_CARET, cx + align_offset(st->align,cw-vis*cwid) + imax(0,cp - start) * cwid, cy + (lh - gh) / 2, 1, gh, st->color, n);
    }
    return lh;
}

static int lay_box(wnode *n, int x, int y, int cbw, int force_w) {
    const wstyle *st = &n->st;
    if (g_depth > MAX_DEPTH) { g_trail = 0; n->bx = x; n->by = y; n->bw_ = 0; n->bh_ = 0; return 0; }
    g_depth++;

    n->flags = (uint8_t)((n->flags & ~WNF_HASH) | (js_has_handler(n) ? WNF_HASH : 0));
    n->ly = y;
    int item0 = P->nitems;

    int ml = mval(st->ml), mr = mval(st->mr);
    int bl = st->bw[3], br = st->bw[1], bt = st->bw[0], bb = st->bw[2];
    int pl = st->pl, pr = st->pr, pt = st->pt, pb = st->pb;
    int extra = bl + br + pl + pr;
    int bwid;
    int auto_l = st->ml == W_AUTO, auto_r = st->mr == W_AUTO;
    if (force_w >= 0) bwid = force_w;
    else {
        int cwv = -1;
        if (st->width >= 0) cwv = st->width;
        else if (st->width_pct >= 0) cwv = cbw * st->width_pct / 100;
        if (cwv >= 0) bwid = st->box_border ? cwv : cwv + extra;
        else bwid = cbw - ml - mr;
        if (cwv < 0 && st->display == D_TABLE) { int nw = nat_content(n, 0) + extra + 8; if (nw < bwid) bwid = nw; }
        int fixed = cwv >= 0;
        if (st->maxw >= 0 || st->maxw_pct >= 0) {
            int mx = st->maxw >= 0 ? st->maxw : cbw * st->maxw_pct / 100;
            int lim = st->box_border ? mx : mx + extra;
            if (bwid > lim) { bwid = lim; fixed = 1; }
        }
        if (st->minw >= 0) { int lim = st->box_border ? st->minw : st->minw + extra; if (bwid < lim) bwid = lim; }
        if (fixed && (auto_l || auto_r)) {
            int rem = cbw - bwid;
            if (rem < 0) rem = 0;
            if (auto_l && auto_r) ml = mr = rem / 2;
            else if (auto_l) ml = imax(0,rem - mr);
            else mr = imax(0,rem - ml);
        }
    }
    if (bwid < extra) bwid = extra;
    int bx = x + ml;
    int cw = bwid - extra;
    int cx = bx + bl + pl, cy = y + bt + pt;

    reserve_box(n);
    int first_child_item = P->nitems;
    (void)first_child_item;

    int ch;
    int collapsible = (bb == 0 && pb == 0) && force_w < 0 && st->display != D_INLINE_BLOCK &&
                      st->display != D_FLEX && st->display != D_GRID && st->display != D_TABLE;
    g_trail = 0;
    if (is_replaced(n)) { ch = lay_replaced(n, cx, cy, cw); g_trail = 0; }
    else if (st->display == D_TABLE) { ch = lay_table(n, cx, cy, cw); g_trail = 0; }
    else if (st->display == D_FLEX || st->display == D_GRID || st->inline_layout) { ch = lay_flex(n, cx, cy, cw); g_trail = 0; }
    else {
        if (st->display == D_LIST_ITEM) list_marker(n, cx, cy);
        ch = lay_flow(n, cx, cy, cw, collapsible);
    }
    int trail = g_trail;

    if (st->height >= 0) {
        int hh = st->box_border ? st->height - bt - bb - pt - pb : st->height;
        ch = imax(0, hh);
        trail = 0;
    }
    if (st->minh >= 0) {
        int mh = st->box_border ? st->minh - bt - bb - pt - pb : st->minh;
        if (ch < mh) { ch = mh; trail = 0; }
    }
    int h = bt + pt + ch + pb + bb;
    if (n->tag == TAG_HR && h < 1) h = 1;
    patch_box(n, bx, y, bwid, h);
    n->bx = bx; n->by = y; n->bw_ = bwid; n->bh_ = h;
    if (st->pos) {
        lay_abs(n, bx + bl, y + bt, bwid - bl - br, h - bt - bb);
        if (st->pos == 1) {
            int dx = 0, dy = 0;
            int L = st->off[3], R = st->off[1], T = st->off[0], B = st->off[2];
            if (st->off_pct[3] >= 0) L = cbw * st->off_pct[3] / 100;
            if (st->off_pct[1] >= 0) R = cbw * st->off_pct[1] / 100;
            if (L != W_AUTO) dx = L; else if (R != W_AUTO) dx = -R;
            if (T != W_AUTO && st->off_pct[0] < 0) dy = T; else if (B != W_AUTO && st->off_pct[2] < 0) dy = -B;
            if (dx || dy) { translate(item0, P->nitems, dx, dy); n->bx += dx; n->by += dy; }
        }
    }
    g_trail = trail;
    g_depth--;
    return h;
}

static int off_val(const wstyle *s, int i, int base) {
    if (s->off_pct[i] >= 0) return base * s->off_pct[i] / 100;
    return s->off[i];
}

static void lay_abs_one(wnode *c, int cbx, int cby, int cbw, int cbh) {
    wstyle *s = &c->st;
    int saved = s->display;
    s->display = s->abs_disp;
    int l = off_val(s, 3, cbw), r = off_val(s, 1, cbw), t = off_val(s, 0, cbh), b = off_val(s, 2, cbh);
    int ml = mval(s->ml), mr = mval(s->mr), mt = mval(s->mt), mb = mval(s->mb);
    int fw = -1;
    if (!is_replaced(c) && s->width < 0 && s->width_pct < 0) {
        if (l != W_AUTO && r != W_AUTO) fw = imax(0, cbw - l - r - ml - mr);
        else {
            int nat = lay_nat_w(P, c) + 2;
            int room = cbw - (l != W_AUTO ? l : 0) - (r != W_AUTO ? r : 0) - ml - mr;
            fw = imax(0, nat < room ? nat : room);
        }
    }
    int sx = c->bx, sy = c->by;       /* static position recorded by lay_flow */
    int px = l != W_AUTO ? cbx + l : (sx > 0 ? sx : cbx);
    int py = t != W_AUTO ? cby + t + mt : (sy > 0 ? sy : cby);
    int need_measure = (l == W_AUTO && r != W_AUTO) || (t == W_AUTO && b != W_AUTO);
    int g_save = g_trail;
    if (need_measure) {
        int from = P->nitems;
        int mh = lay_box(c, 0, 0, cbw, fw);
        int mw = c->bw_;
        P->nitems = from;
        if (l == W_AUTO && r != W_AUTO) px = cbx + cbw - r - mr - mw - ml;
        if (t == W_AUTO && b != W_AUTO) py = cby + cbh - b - mb - mh;
    }
    lay_box(c, px, py, cbw, fw);
    g_trail = g_save;
    s->display = saved;
}

/* Lays out absolute/fixed descendants whose nearest positioned ancestor is cb. */
static void lay_abs(wnode *cb, int cbx, int cby, int cbw, int cbh) {
    wnode *c = cb->first;
    while (c) {
        int descend = 0;
        if (c->kind == 0) {
            if (c->st.pos >= 2 && c->st.abs_disp) lay_abs_one(c, cbx, cby, cbw, cbh);
            else if (c->st.pos == 0 && c->st.display != D_NONE && c->first) descend = 1;
        }
        if (descend) { c = c->first; continue; }
        while (c && c != cb && !c->next) c = c->parent;
        if (!c || c == cb) break;
        c = c->next;
    }
}

void lay_run(wpage *pg, int width) {
    P = pg;
    pg->nitems = 0;
    wa_reset(&pg->lay);
    g_depth = 0; g_overflow = 0; frag_top = 0; g_trail = 0; il = 0;
    if (width < 64) width = 64;
    pg->layout_w = width;
    int32_t bg = 0xFFFFFF;
    if (pg->html && pg->html->st.bg >= 0) bg = pg->html->st.bg;
    else if (pg->body && pg->body->st.bg >= 0) bg = pg->body->st.bg;
    pg->canvas_bg = bg;
    int h = 0;
    if (pg->body) {
        h = lay_box(pg->body, 0, 0, width, -1);
        h += mval(pg->body->st.mb) + g_trail;
        if (!pg->body->st.pos) { int gt = g_trail; lay_abs(pg->body, 0, 0, width, h < 600 ? 600 : h); g_trail = gt; }
    }
    pg->doc_h = h;
    pg->need_layout = 0;
}

void web_draw_text_px(const web_gfx_t *g, int x, int y, const char *s, int n, uint32_t color, int px, int bold) {
    if (g->text_px) {
       g->text_px(g->user, x, y, s, n, color, px, bold);
        return;
    }
    if (px <= 20) {
        g->text(g->user, x, y, s, n, color);
        if (bold) g->text(g->user, x + 1, y, s, n, color);
        return;
    }
    int cwid = web_cell_w(px);
    for (int k = 0; k < n; k++) {
        const uint8_t *gl = font8x18[(uint8_t)s[k]];
        int gx = x + k * cwid;
        for (int pass = 0; pass <= (bold ? 1 : 0); pass++)
            for (int row = 0; row < 18; row++) {
                uint8_t bits = gl[row];
                if (!bits) continue;
                int y0 = y + row * px / 18, y1 = y + (row + 1) * px / 18;
                if (y1 <= y0) y1 = y0 + 1;
                int col = 0;
                while (col < 8) {
                    if (!(bits & (0x80 >> col))) { col++; continue; }
                    int run = 0;
                    while (col + run < 8 && (bits & (0x80 >> (col + run)))) run++;
                    int x0 = gx + col * px / 18 + pass, x1 = gx + (col + run) * px / 18 + pass;
                    if (x1 <= x0) x1 = x0 + 1;
                    g->rect(g->user, x0, y0, x1 - x0, y1 - y0, color);
                    col += run;
                }
            }
    }
}


typedef struct { const web_gfx_t *g; int ox, oy, vw, vh; int32_t canvas; } pctx;

static void pspan(const pctx *c, int x, int y, int w, int h, int32_t color) {
    if (color < 0 || w <= 0 || h <= 0) return;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > c->vw) w = c->vw - x;
    if (y + h > c->vh) h = c->vh - y;
    if (w > 0 && h > 0) c->g->rect(c->g->user, c->ox + x, c->oy + y, w, h, (uint32_t)color);
}

static int32_t pmix(int32_t base, int32_t c, int a) {
    if (a >= 255) return c;
    if (a <= 0) return base;
    int r = ((((base >> 16) & 255) * (255 - a)) + (((c >> 16) & 255) * a) + 127) / 255;
    int g = ((((base >> 8) & 255) * (255 - a)) + (((c >> 8) & 255) * a) + 127) / 255;
    int b = (((base & 255) * (255 - a)) + ((c & 255) * a) + 127) / 255;
    return (r << 16) | (g << 8) | b;
}

static int isqrt32_(uint32_t v) {
    uint32_t r = 0, bit = 1u << 30;
    while (bit > v) bit >>= 2;
    while (bit) {
        if (v >= r + bit) { v -= r + bit; r = (r >> 1) + bit; } else r >>= 1;
        bit >>= 2;
    }
    return (int)r;
}

static int corner_edge256(int r, int dy) {
    uint32_t r256 = (uint32_t)r * 256u;
    uint32_t d256 = (uint32_t)((2 * r - 2 * dy - 1) * 128);
    return (int)r256 - isqrt32_(r256 * r256 - d256 * d256);
}

static int32_t grad_color(const wstyle *st, int t) {
    int seg = st->gn - 1;
    int pos = t * seg;
    int i = pos / 1024;
    if (i >= seg) i = seg - 1;
    if (i < 0) i = 0;
    int f = pos - i * 1024;
    if (f < 0) f = 0; if (f > 1024) f = 1024;
    return pmix(st->gcol[i], st->gcol[i + 1], (f * 255) / 1024);
}

static int32_t backdrop_at(const pctx *c, const wnode *q, int px, int py) {
    for (; q; q = q->parent) {
        const wstyle *st = &q->st;
        if (st->gn >= 2 && q->bw_ > 0 && q->bh_ > 0) {
            int dir = st->gdir;
            if (dir == 4) dir = (q->bw_ >= q->bh_) ? 1 : 0;
            int vertical = (dir == 0 || dir == 2), rev = (dir == 2 || dir == 3);
            int len = vertical ? q->bh_ : q->bw_;
            int p = vertical ? (py - q->by) : (px - q->bx);
            if (p < 0) p = 0;
            if (p >= len) p = len - 1;
            int t = (p * 1024) / len;
            if (rev) t = 1024 - t;
            return grad_color(st, t);
        }
        if (st->bg >= 0) return st->bg;
    }
    return c->canvas;
}

static void pfill(const pctx *c, int x, int y, int w, int h, const wstyle *st) {
    if (st->gn < 2) { pspan(c, x, y, w, h, st->bg); return; }
    int dir = st->gdir;
    if (dir == 4) dir = (w >= h) ? 1 : 0;
    int vertical = (dir == 0 || dir == 2), rev = (dir == 2 || dir == 3);
    int len = vertical ? h : w;
    if (len <= 0) return;
    int step = 2;
    if (len / step > 96) step = (len + 95) / 96;
    for (int p = 0; p < len; p += step) {
        int sz = (p + step <= len) ? step : len - p;
        int t = ((p + sz / 2) * 1024) / len;
        if (rev) t = 1024 - t;
        int32_t col = grad_color(st, t);
        if (vertical) pspan(c, x, y + p, w, sz, col); else pspan(c, x + p, y, sz, h, col);
    }
}

static int32_t edge_fill(const wstyle *st, int right, int dy, int h) {
    if (st->gn < 2) return st->bg;
    int dir = st->gdir;
    if (dir == 1 || dir == 3 || dir == 4) {
        int to_right = (dir != 3);
        return (right == to_right) ? st->gcol[st->gn - 1] : st->gcol[0];
    }
    int t = (dy * 1024) / (h > 0 ? h : 1);
    if (dir == 2) t = 1024 - t;
    return grad_color(st, t);
}

static void pcorners(const pctx *c, int x, int y, int w, int h, int r, const int32_t *outs, const wstyle *st) {
    for (int dy = 0; dy < r; dy++) {
        int e = corner_edge256(r, dy), full = e >> 8, frac = e & 255;
        for (int side = 0; side < 2; side++) {
            int yy = side ? y + h - 1 - dy : y + dy;
            int fy = side ? h - 1 - dy : dy;
            int32_t ol = outs[side * 2], orr = outs[side * 2 + 1];
            pspan(c, x, yy, full, 1, ol);
            pspan(c, x + w - full, yy, full, 1, orr);
            if (frac) {
                pspan(c, x + full, yy, 1, 1, pmix(ol, edge_fill(st, 0, fy, h), 255 - frac));
                pspan(c, x + w - full - 1, yy, 1, 1, pmix(orr, edge_fill(st, 1, fy, h), 255 - frac));
            }
        }
    }
}

static void pring(const pctx *c, int x, int y, int w, int h, int r, int bw, int32_t bcol, const int32_t *outs, int32_t fill) {
    if (bw <= 0) return;
    if (bw > w / 2) bw = w / 2;
    if (bw > h / 2) bw = h / 2;
    int ri = r - bw; if (ri < 0) ri = 0;
    int T = r > bw ? r : bw;
    if (T * 2 > h) T = h / 2;
    for (int zone = 0; zone < 2; zone++) {
        for (int d = 0; d < T; d++) {
            int yy = zone ? y + h - 1 - d : y + d;
            int eo = (d < r) ? corner_edge256(r, d) : 0;
            int os = eo >> 8, ofrac = eo & 255;
            if (ofrac) {
                pspan(c, x + os, yy, 1, 1, pmix(outs[zone * 2], bcol, 255 - ofrac));
                pspan(c, x + w - os - 1, yy, 1, 1, pmix(outs[zone * 2 + 1], bcol, 255 - ofrac));
            }
            int ostart = ofrac ? os + 1 : os;
            if (d < bw) { pspan(c, x + ostart, yy, w - 2 * ostart, 1, bcol); continue; }
            int di = d - bw;
            int ei = (di < ri) ? corner_edge256(ri, di) : 0;
            int il256 = bw * 256 + ei, il = il256 >> 8, ifrac = il256 & 255;
            pspan(c, x + ostart, yy, il - ostart, 1, bcol);
            pspan(c, x + w - il, yy, il - ostart, 1, bcol);
            if (ifrac) {
                int32_t m = pmix(bcol, fill, 255 - ifrac);
                pspan(c, x + il, yy, 1, 1, m);
                pspan(c, x + w - il - 1, yy, 1, 1, m);
            }
        }
    }
    int mid = h - 2 * T;
    if (mid > 0) { pspan(c, x, y + T, bw, mid, bcol); pspan(c, x + w - bw, y + T, bw, mid, bcol); }
}

static void prrect(const pctx *c, int x, int y, int w, int h, int r, int32_t col, int32_t outside) {
    if (w <= 0 || h <= 0) return;
    int mr = (w < h ? w : h) / 2;
    if (r > mr) r = mr;
    for (int d = 0; d < r; d++) {
        int e = corner_edge256(r, d), os = e >> 8, frac = e & 255;
        int start = frac ? os + 1 : os;
        for (int zone = 0; zone < 2; zone++) {
            int yy = zone ? y + h - 1 - d : y + d;
            pspan(c, x + start, yy, w - 2 * start, 1, col);
            if (frac) {
                int32_t m = pmix(outside, col, 255 - frac);
                pspan(c, x + os, yy, 1, 1, m);
                pspan(c, x + w - os - 1, yy, 1, 1, m);
            }
        }
    }
    if (h - 2 * r > 0) pspan(c, x, y + r, w, h - 2 * r, col);
}

static int shadow_layers(int blur) { return blur < 2 ? 1 : (blur / 3 > 5 ? 5 : (blur / 3 < 2 ? 2 : blur / 3)); }

static int32_t shadow_color_at(const wstyle *st, int x, int y, int w, int h, int px, int py, int32_t backdrop) {
    int blur = st->sh_blur, layers = shadow_layers(blur);
    int32_t col = backdrop;
    for (int k = 0; k < layers; k++) {
        int ex = (blur * (layers - k)) / layers;
        int a = blur ? (st->sh_alpha * (k + 1)) / (layers * 2) : st->sh_alpha;
        int lx = x + st->sh_dx - ex, ly = y + st->sh_dy - ex, lw = w + 2 * ex, lh = h + 2 * ex;
        if (px >= lx && px < lx + lw && py >= ly && py < ly + lh) col = pmix(backdrop, st->sh_col, a);
    }
    return col;
}

static void pshadow(const pctx *c, int x, int y, int w, int h, int r, const wstyle *st, int32_t backdrop) {
    int blur = st->sh_blur;
    int layers = shadow_layers(blur);
    for (int k = 0; k < layers; k++) {
        int ex = (blur * (layers - k)) / layers;
        int a = blur ? (st->sh_alpha * (k + 1)) / (layers * 2) : st->sh_alpha;
        prrect(c, x + st->sh_dx - ex, y + st->sh_dy - ex, w + 2 * ex, h + 2 * ex, r + ex, pmix(backdrop, st->sh_col, a), backdrop);
    }
}

static int ring_ok(const wstyle *st) {
    return st->radius && st->bw[0] > 0 && st->bw[0] == st->bw[1] && st->bw[1] == st->bw[2] && st->bw[2] == st->bw[3]
        && st->bc[0] >= 0 && st->bc[0] == st->bc[1] && st->bc[1] == st->bc[2] && st->bc[2] == st->bc[3];
}

static void paint_fancy_box(const pctx *c, const wnode *nd, const witem *it, int y) {
    const wstyle *st = &nd->st;
    int x = it->x, w = it->w, h = it->h;
    int px = it->x, py = it->y;
    int32_t outs[4];
    outs[0] = backdrop_at(c, nd->parent, px, py);
    outs[1] = backdrop_at(c, nd->parent, px + w - 1, py);
    outs[2] = backdrop_at(c, nd->parent, px, py + h - 1);
    outs[3] = backdrop_at(c, nd->parent, px + w - 1, py + h - 1);
    int32_t outside = backdrop_at(c, nd->parent, px + w / 2, py + h / 2);
    if (st->sh_col >= 0 && st->sh_alpha && (st->bg >= 0 || st->gn >= 2)) {
        int32_t bd[4] = { outs[0], outs[1], outs[2], outs[3] };
        outs[0] = shadow_color_at(st, px, py, w, h, px, py, bd[0]);
        outs[1] = shadow_color_at(st, px, py, w, h, px + w - 1, py, bd[1]);
        outs[2] = shadow_color_at(st, px, py, w, h, px, py + h - 1, bd[2]);
        outs[3] = shadow_color_at(st, px, py, w, h, px + w - 1, py + h - 1, bd[3]);
    }
    int r = st->radius, mr = (w < h ? w : h) / 2;
    if (r > mr) r = mr;
    int has_fill = (st->bg >= 0) || st->gn >= 2;
    int ring = ring_ok(st);
    int no_border = (st->bw[0] | st->bw[1] | st->bw[2] | st->bw[3]) == 0;
    if (st->sh_col >= 0 && st->sh_alpha && has_fill) pshadow(c, x, y, w, h, r, st, outside);
    if (has_fill) pfill(c, x, y, w, h, st);
    if (r > 0 && (ring || no_border)) {
        if (has_fill) pcorners(c, x, y, w, h, r, outs, st);
        if (ring) pring(c, x, y, w, h, r, st->bw[0], st->bc[0], outs, has_fill ? edge_fill(st, 0, h / 2, h) : outside);
    }
}

void wpage_paint(wpage *pg, const web_gfx_t *g, int ox, int oy, int vw, int vh, int scroll) {
    pctx pc; pc.g = g; pc.ox = ox; pc.oy = oy; pc.vw = vw; pc.vh = vh; pc.canvas = pg->canvas_bg;
    g->rect(g->user, ox, oy, vw, vh, (uint32_t)pg->canvas_bg);
    for (int i = 0; i < pg->nitems; i++) {
        const witem *it = &pg->items[i];
        int y = it->y - scroll;
        if (y >= vh || y + it->h <= 0 || it->x >= vw || it->x + it->w <= 0) continue;
        switch (it->kind) {
        case WI_RECT: {
            {
                const wnode *nd = it->node;
                if (nd && nd->kind == 0 && nd->box_item >= 0 && i >= nd->box_item && i <= nd->box_item + 4) {
                    const wstyle *bs = &nd->st;
                    int fancy = bs->radius || bs->gn >= 2 || bs->sh_col >= 0;
                    if (fancy) {
                        if (i == nd->box_item) { paint_fancy_box(&pc, nd, it, y); break; }
                        if (ring_ok(bs)) break;
                    }
                }
            }
            if (it->color < 0 || it->w <= 0 || it->h <= 0) break;
            int x0 = it->x, y0 = y, w = it->w, h = it->h;
            if (x0 < 0) { w += x0; x0 = 0; }
            if (y0 < 0) { h += y0; y0 = 0; }
            if (x0 + w > vw) w = vw - x0;
            if (y0 + h > vh) h = vh - y0;
            if (w > 0 && h > 0) g->rect(g->user, ox + x0, oy + y0, w, h, (uint32_t)it->color);
            break; }
        case WI_TEXT:
            web_draw_text_px(g, ox + it->x, oy + y, it->text, it->len, (uint32_t)it->color, it->px, it->bold);
            if (it->ul) {
                int lead = (it->len > 0 && it->text[0] == ' ') ? web_cell_w(it->px) : 0;
                if (it->ul & 1) g->rect(g->user, ox + it->x + lead, oy + y + it->h - 1, it->w - lead, 1, (uint32_t)it->color);
                if (it->ul & 2) g->rect(g->user, ox + it->x + lead, oy + y + it->h / 2, it->w - lead, 1, (uint32_t)it->color);
            }
            break;
        case WI_IMG:
            g->image(g->user, ox + it->x, oy + y, it->w, it->h, it->img, it->iw, it->ih);
            break;
        case WI_CARET:
            if (it->node == pg->focus && pg->focus && (((pg->host && pg->host->now_ms ? pg->host->now_ms(pg->host->user) : 0) / 500) & 1) == 0)
                g->rect(g->user, ox + it->x, oy + y, 1, it->h, (uint32_t)it->color);
            break;
        default: break;
        }
    }
    if (pg->focus && pg->focus->bw_ > 0) {
        const wnode *f = pg->focus;
        int y = f->by - scroll;
        if (y < vh && y + f->bh_ > 0) {
            g->rect(g->user, ox + f->bx, oy + y, f->bw_, 1, 0x1A73E8);
            g->rect(g->user, ox + f->bx, oy + y + f->bh_ - 1, f->bw_, 1, 0x1A73E8);
            g->rect(g->user, ox + f->bx, oy + y, 1, f->bh_, 0x1A73E8);
            g->rect(g->user, ox + f->bx + f->bw_ - 1, oy + y, 1, f->bh_, 0x1A73E8);
        }
    }
}

static wnode *find_ancestor_tag(wnode *n, int tag) {
    for (; n; n = n->parent) if (n->kind == 0 && n->tag == tag) return n;
    return 0;
}

static uint32_t cp1251_to_cp(unsigned c) {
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

static void url_pct(unsigned c, char *out, int *o) {
    static const char hx[] = "0123456789ABCDEF";
    out[(*o)++] = '%'; out[(*o)++] = hx[(c >> 4) & 15]; out[(*o)++] = hx[c & 15];
}

/* Internal text is cp1251; servers expect UTF-8 percent-encoding. */
static void url_enc(const char *s, char *out, int *o, int cap) {
    for (; *s && *o < cap - 8; s++) {
        unsigned char c = (unsigned char)*s;
        if (w_isalpha(c) && c < 0x80) out[(*o)++] = (char)c;
        else if (w_isdigit(c) || c == '-' || c == '_' || c == '.' || c == '~') out[(*o)++] = (char)c;
        else if (c == ' ') out[(*o)++] = '+';
        else if (c < 0x80) url_pct(c, out, o);
        else {
            uint32_t cp = cp1251_to_cp(c);
            if (cp < 0x80) url_pct(cp, out, o);
            else if (cp < 0x800) { url_pct(0xC0 | (cp >> 6), out, o); url_pct(0x80 | (cp & 0x3F), out, o); }
            else { url_pct(0xE0 | (cp >> 12), out, o); url_pct(0x80 | ((cp >> 6) & 0x3F), out, o); url_pct(0x80 | (cp & 0x3F), out, o); }
        }
    }
}

static void form_query(wpage *pg, wnode *form, char *out, int cap) {
    (void)pg;
    int o = 0;
    wnode *root = form;
    for (wnode *c = root->first; c; ) {
        if (c->kind == 0 && (c->tag == TAG_INPUT || c->tag == TAG_TEXTAREA || c->tag == TAG_SELECT)) {
            const char *nm = dom_attr(c, "name");
            const char *t = c->tag == TAG_INPUT ? input_type(c) : "text";
            int ok = nm && nm[0] && !w_ieq(t, "submit") && !w_ieq(t, "button") && !w_ieq(t, "reset");
            if ((w_ieq(t, "checkbox") || w_ieq(t, "radio")) && !dom_attr(c, "checked")) ok = 0;
            if (ok && w_ieq(t, "hidden")) { const char *hv = dom_attr(c, "value"); if (!hv || !hv[0] || w_len(hv) > 12) ok = 0; }
            if (ok) {
                const char *v;
                char tmp[96];
                if (c->tag == TAG_SELECT) {
                    const wnode *cur = select_current(c);
                    tmp[0] = 0;
                    if (cur) { const char *vv = dom_attr(cur, "value"); if (vv) w_scopy(tmp, sizeof tmp, vv); else dom_text_content(cur, tmp, sizeof tmp); }
                    v = tmp;
                } else v = dom_attr(c, "value") ? dom_attr(c, "value") : (w_ieq(t, "checkbox") ? "on" : "");
                if (o && o < cap - 1) out[o++] = '&';
                url_enc(nm, out, &o, cap);
                if (o < cap - 1) out[o++] = '=';
                url_enc(v, out, &o, cap);
            }
        }
        if (c->first) c = c->first;
        else { while (c && c != root && !c->next) c = c->parent; if (!c || c == root) break; c = c->next; }
    }
    out[o] = 0;
}

static int do_submit(wpage *pg, wnode *form) {
    js_run_handlers(pg, form, WEV_SUBMIT, 0);
    if (js_event_prevented(pg)) { pg->changed = 1; return 0; }
    const char *act = dom_attr(form, "action");
    char base[768], q[200];
    web_resolve_url(pg->url, act ? act : "", base, sizeof base);
    { int k = 0; while (base[k] && base[k] != '?' && base[k] != '#') k++; base[k] = 0; }
    form_query(pg, form, q, sizeof q);
    w_scopy(pg->nav_url, sizeof pg->nav_url, base);
    if (q[0]) { w_scat(pg->nav_url, sizeof pg->nav_url, "?"); w_scat(pg->nav_url, sizeof pg->nav_url, q); }
    pg->nav_pending = 1;
    return 1;
}

static wnode *hit_node(wpage *pg, int x, int y) {
    for (int i = pg->nitems - 1; i >= 0; i--) {
        const witem *it = &pg->items[i];
        if (!it->node || it->w <= 0 || it->h <= 0) continue;
        if (x >= it->x && x < it->x + it->w && y >= it->y && y < it->y + it->h) return it->node;
    }
    return 0;
}

static void set_focus(wpage *pg, wnode *n) {
    if (pg->focus == n) return;
    pg->focus = n;
    if (n) {
        const char *v = n->tag == TAG_SELECT ? "" : input_value(n);
        n->caret = w_len(v);
    }
    pg->need_layout = 1; pg->changed = 1;
}

static void radio_group_clear(wpage *pg, wnode *keep) {
    const char *nm = dom_attr(keep, "name");
    if (!nm || !nm[0]) return;
    wnode *root = pg->body;
    for (wnode *c = root; c; ) {
        if (c != keep && c->kind == 0 && c->tag == TAG_INPUT && w_ieq(input_type(c), "radio")) {
            const char *n2 = dom_attr(c, "name");
            if (n2 && w_eq(n2, nm)) dom_remove_attr(c, "checked");
        }
        if (c->first) c = c->first;
        else { while (c && c != root && !c->next) c = c->parent; if (!c || c == root) break; c = c->next; }
    }
}

int wpage_click(wpage *pg, int x, int y) {
    pg->nav_pending = 0;
    wnode *t = hit_node(pg, x, y);
    if (!t) { if (pg->focus) set_focus(pg, 0); return 0; }

    wnode *fo = 0;
    for (wnode *a = t; a; a = a->parent)
        if (a->kind == 0 && ((a->tag == TAG_INPUT && !input_is_check(a) && !input_is_button(a)) || a->tag == TAG_TEXTAREA)) { fo = a; break; }
    if (fo != pg->focus) set_focus(pg, fo);
    else if (fo) {  }

    js_run_handlers(pg, t, WEV_CLICK, 0);
    pg->need_layout = 1; pg->changed = 1;
    if (js_event_prevented(pg)) return pg->nav_pending;
    if (pg->nav_pending) return 1;

    for (wnode *a = t; a; a = a->parent) {
        if (a->kind != 0) continue;
        if (a->tag == TAG_INPUT && input_is_check(a)) {
            if (w_ieq(input_type(a), "radio")) { radio_group_clear(pg, a); dom_set_attr(pg, a, "checked", ""); }
            else if (dom_attr(a, "checked")) dom_remove_attr(a, "checked"); else dom_set_attr(pg, a, "checked", "");
            js_run_handlers(pg, a, WEV_CHANGE, 0);
            return 0;
        }
        if (a->tag == TAG_SELECT) {
            wnode *opts[40]; int no = 0, cur = 0;
            for (wnode *o = a->first; o && no < 40; o = o->next) if (o->kind == 0 && o->tag == TAG_OPTION) { if (dom_attr(o, "selected")) cur = no; opts[no++] = o; }
            if (no) {
                for (int i = 0; i < no; i++) dom_remove_attr(opts[i], "selected");
                dom_set_attr(pg, opts[(cur + 1) % no], "selected", "");
                js_run_handlers(pg, a, WEV_CHANGE, 0);
            }
            return 0;
        }
        if (a->tag == TAG_BUTTON || (a->tag == TAG_INPUT && input_is_button(a))) {
            const char *ty = a->tag == TAG_BUTTON ? dom_attr(a, "type") : input_type(a);
            wnode *form = find_ancestor_tag(a, TAG_FORM);
            if (form && (!ty || w_ieq(ty, "submit"))) return do_submit(pg, form);
            if (form && ty && w_ieq(ty, "reset")) { }
            return 0;
        }
        if (a->tag == TAG_A) {
            const char *href = dom_attr(a, "href");
            if (!href || !href[0]) return 0;
            if (w_nieq(href, "javascript:", 11)) { js_run_script(pg, href + 11, "href"); pg->need_style = 1; pg->changed = 1; return pg->nav_pending; }
            if (href[0] == '#') {
                w_scopy(pg->hash, sizeof pg->hash, href + 1);
                int ay = href[1] ? wpage_anchor_y(pg, href + 1) : 0;
                pg->scroll_to = ay >= 0 ? ay : -1;
                return 0;
            }
            web_resolve_url(pg->url, href, pg->nav_url, sizeof pg->nav_url);
            pg->nav_pending = 1;
            return 1;
        }
    }
    return 0;
}

int wpage_text_input_focused(wpage *pg) { return pg->focus != 0; }

static void value_set(wpage *pg, wnode *n, const char *v) { dom_set_attr(pg, n, "value", v); }

int wpage_key(wpage *pg, int code, int ctrl) {
    wnode *f = pg->focus;
    if (!f) return 0;
    if (code == K_ESC) { set_focus(pg, 0); return 1; }
    if (code == K_TAB) {
        wnode *c = f;
        for (int guard = 0; guard < 100000; guard++) {
            if (c->first) c = c->first;
            else { while (c && !c->next) c = c->parent; if (!c) c = pg->body; else c = c->next; }
            if (!c) break;
            if (c->kind == 0 && ((c->tag == TAG_INPUT && !input_is_check(c) && !input_is_button(c)) || c->tag == TAG_TEXTAREA) && c->st.display != D_NONE) { set_focus(pg, c); return 1; }
            if (c == f) break;
        }
        return 1;
    }
    const char *v = f->tag == TAG_TEXTAREA ? dom_attr(f, "value") : input_value(f);
    if (!v) v = "";
    int l = w_len(v);
    int cp = f->caret; if (cp > l) cp = l; if (cp < 0) cp = 0;
    int changed = 0;
    char buf[512];
    if (code == K_LEFT) { if (cp > 0) f->caret = cp - 1; pg->need_layout = 1; pg->changed = 1; return 1; }
    if (code == K_RIGHT) { if (cp < l) f->caret = cp + 1; pg->need_layout = 1; pg->changed = 1; return 1; }
    if (code == K_HOME) { f->caret = 0; pg->need_layout = pg->changed = 1; return 1; }
    if (code == K_END) { f->caret = l; pg->need_layout = pg->changed = 1; return 1; }
    if (code == K_ENTER) {
        if (f->tag == TAG_TEXTAREA && l < 500) {
            for (int i = 0; i < cp; i++) buf[i] = v[i];
            buf[cp] = '\n';
            for (int i = cp; i <= l; i++) buf[i + 1] = v[i];
            value_set(pg, f, buf); f->caret = cp + 1; changed = 1;
        } else {
            js_run_handlers(pg, f, WEV_CHANGE, 0);
            wnode *form = find_ancestor_tag(f, TAG_FORM);
            if (form) do_submit(pg, form);
            pg->need_layout = pg->changed = 1;
            return 1;
        }
    } else if (code == K_BACKSPACE) {
        if (cp > 0) {
            for (int i = 0; i < cp - 1; i++) buf[i] = v[i];
            for (int i = cp; i <= l; i++) buf[i - 1] = v[i];
            value_set(pg, f, buf); f->caret = cp - 1; changed = 1;
        }
    } else if (code == K_DELETE) {
        if (cp < l) {
            for (int i = 0; i < cp; i++) buf[i] = v[i];
            for (int i = cp + 1; i <= l; i++) buf[i - 1] = v[i];
            value_set(pg, f, buf); changed = 1;
        }
    } else if (code >= 32 && code < 256 && !ctrl && l < 500) {
        for (int i = 0; i < cp; i++) buf[i] = v[i];
        buf[cp] = (char)code;
        for (int i = cp; i <= l; i++) buf[i + 1] = v[i];
        value_set(pg, f, buf); f->caret = cp + 1; changed = 1;
    } else if (code == K_UP || code == K_DOWN) return 0;
    else return code >= 0x100 ? 0 : 1;
    if (changed) { js_run_handlers(pg, f, WEV_INPUT, code); }
    pg->need_layout = 1; pg->changed = 1;
    return 1;
}

wnode *wpage_by_id(wpage *pg, const char *id) { return pg->body ? dom_find_id(pg->body, id) : 0; }

int wpage_anchor_y(wpage *pg, const char *name) {
    wnode *n = wpage_by_id(pg, name);
    if (!n) {
        for (wnode *c = pg->body; c; ) {
            if (c->kind == 0 && c->tag == TAG_A) { const char *nm = dom_attr(c, "name"); if (nm && w_eq(nm, name)) { n = c; break; } }
            if (c->first) c = c->first;
            else { while (c && c != pg->body && !c->next) c = c->parent; if (!c || c == pg->body) break; c = c->next; }
        }
    }
    if (!n) return -1;
    return n->by > 0 ? n->by : n->ly;
}

wpage *wpage_new(webhost_t *host) {
    wpage *pg = (wpage *)web_raw_alloc(sizeof(wpage));
    if (!pg) return 0;
    uint8_t *b = (uint8_t *)pg;
    for (unsigned i = 0; i < sizeof *pg; i++) b[i] = 0;
    pg->host = host;
    pg->scroll_to = -1;
    pg->layout_w = 800; pg->viewport_h = 600;
    /* Keep pages within the kernel's fixed 48 MiB heap. Retry the entire
       allocation profile, releasing partial arenas before trying smaller ones. */
    static const uint32_t profiles[][4] = {
        {8u*1024*1024, 2u*1024*1024, 2u*1024*1024, 2u*1024*1024},
        {4u*1024*1024, 2u*1024*1024, 1u*1024*1024, 1u*1024*1024},
        {2u*1024*1024, 1u*1024*1024, 512u*1024, 512u*1024}
    };
    int ok=0;
    for(unsigned i=0;i<sizeof profiles/sizeof profiles[0];i++) {
        uint32_t d=profiles[i][0];
        if(wa_init(&pg->doc,d+16384u) && wa_init(&pg->js,profiles[i][1]) &&
           wa_init(&pg->lay,profiles[i][2]) && wa_init(&pg->css,profiles[i][3])) {
            pg->doc.cap=d;ok=1;break;
        }
        wa_free(&pg->doc);wa_free(&pg->js);wa_free(&pg->lay);wa_free(&pg->css);
    }
    if(!ok){wpage_free(pg);return 0;}
    return pg;
}

void wpage_free(wpage *pg) {
    if (!pg) return;
    js_free(pg);
    if (pg->items) web_raw_free(pg->items);
    if (pg->match_buf) web_raw_free(pg->match_buf);
    if (pg->body) {
        for (wnode *c = pg->body; c; ) {
            if (c->kind == 0 && c->img) { web_raw_free(c->img); c->img = 0; }
            if (c->first) c = c->first;
            else { while (c && c != pg->body && !c->next) c = c->parent; if (!c || c == pg->body) break; c = c->next; }
        }
    }
    wa_free(&pg->doc); wa_free(&pg->js); wa_free(&pg->lay); wa_free(&pg->css);
    web_raw_free(pg);
}

static int attr_px(wnode *n, const char *name) {
    const char *v = dom_attr(n, name);
    if (!v) return 0;
    int used = 0, x = w_atoi(v, &used);
    for (const char *p = v; *p; p++) if (*p == '%') return 0;
    return x > 0 ? x : 0;
}

static void load_images(wpage *pg) {
    /* inline <svg> elements become replaced elements with a rasterized bitmap */
    for (wnode *c = pg->body; c; ) {
        if (c->kind == 0 && c->name && w_eq(c->name, "svg") && !c->img) {
            char *sb = (char *)web_raw_alloc(131072);
            if (sb) {
                w_scopy(sb, 131072, "<svg");
                for (wattr *a = c->attrs; a; a = a->next) {
                    if (!a->name || !a->val) continue;
                    w_scat(sb, 131072, " "); w_scat(sb, 131072, a->name); w_scat(sb, 131072, "=\"");
                    int o = w_len(sb);
                    for (const char *q = a->val; *q && o < 131072 - 16; q++) sb[o++] = *q == '"' ? '\'' : *q;
                    sb[o] = 0; w_scat(sb, 131072, "\"");
                }
                w_scat(sb, 131072, ">");
                { int o = w_len(sb); dom_serialize(c, sb + o, 131072 - o - 8); }
                w_scat(sb, 131072, "</svg>");
                int w = attr_px(c, "width"), h = attr_px(c, "height");
                uint32_t *px = svg_render(sb, w_len(sb), &w, &h);
                web_raw_free(sb);
                if (px) { c->img = px; c->img_w = w; c->img_h = h; c->tag = TAG_IMG; c->first = c->last = 0; }
            }
        }
        if (c->first) c = c->first;
        else { while (c && c != pg->body && !c->next) c = c->parent; if (!c || c == pg->body) break; c = c->next; }
    }
    if (!pg->host || !pg->host->load_image) return;
    for (wnode *c = pg->body; c; ) {
        if (c->kind == 0 && c->tag == TAG_IMG && !c->img) {
            const char *src = dom_attr(c, "src");
            if (src && src[0]) {
                char url[768];
                web_resolve_url(pg->url, src, url, sizeof url);
                int w = attr_px(c, "width"), h = attr_px(c, "height");
                web_img_err[0] = 0;
                uint32_t *px = pg->host->load_image(pg->host->user, url, &w, &h);
                if (px) { c->img = px; c->img_w = w; c->img_h = h; }
                else if (web_img_err[0]) dom_set_attr(pg, c, "alt", web_img_err);   /* show the reason inside the empty frame */
            }
        }
        if (c->first) c = c->first;
        else { while (c && c != pg->body && !c->next) c = c->parent; if (!c || c == pg->body) break; c = c->next; }
    }
}

int wpage_load(wpage *pg, const char *html, int len, const char *url) {
    w_scopy(pg->url, sizeof pg->url, url ? url : "");
    int rc = html_parse(pg, html, len);
    if (rc) return rc;
    if (pg->doc.overflow && pg->host && pg->host->log)
        pg->host->log(pg->host->user, 1, "page is too large for the DOM arena: the rest of it was skipped");
    if (!pg->html || !pg->head || !pg->body) return -1;
    js_init(pg);
    load_images(pg);
    pg->need_style=1; pg->need_layout=1;
    for (wnode *c = pg->html; c; ) {
        if (c->kind == 0 && c->tag == TAG_SCRIPT) {
            const char *src = dom_attr(c, "src");
            const char *type = dom_attr(c, "type");
            int skip = type && type[0] && !(w_ieq(type, "text/javascript") || w_ieq(type, "application/javascript") || w_ieq(type, "module"));
            if (!skip) {
                if (src && pg->host && pg->host->fetch) {
                    char u[768];
                    web_resolve_url(pg->url, src, u, sizeof u);
                    char *buf = (char *)web_raw_alloc(131072);
                    if (buf) {
                        int got = pg->host->fetch(pg->host->user, u, buf, 131071);
                        if (got > 0) {
                            char *cv = (char *)web_raw_alloc((uint32_t)got + 1);
                            if (cv) { web_utf8_to_1251(buf, got, cv, got + 1); js_run_script(pg, cv, u); web_raw_free(cv); }
                        } else js_report(pg, 1, "cannot load script");
                        web_raw_free(buf);
                    }
                } else {
                    for (wnode *t = c->first; t; t = t->next) if (t->kind == 1) js_run_script(pg, t->text, "inline");
                }
            }
        }
        if (c->first) c = c->first;
        else { while (c && c != pg->html && !c->next) c = c->parent; if (!c || c == pg->html) break; c = c->next; }
    }
    js_fire_load(pg);
    pg->need_style = 1; pg->need_layout = 1; pg->changed = 1;
    if (w_find(pg->url, "#") >= 0) {
        const char *h = pg->url + w_find(pg->url, "#") + 1;
        w_scopy(pg->hash, sizeof pg->hash, h);
    }
    return 0;
}

void wpage_viewport(wpage *pg, int width, int height) {
    if (width < 1 || height < 1) return;
    if (pg->layout_w != width || pg->viewport_h != height) pg->need_style = pg->need_layout = 1;
    pg->layout_w = width; pg->viewport_h = height;
}

void wpage_layout(wpage *pg, int width) {
    wpage_viewport(pg, width, pg->viewport_h);
    if (pg->need_style) css_cascade(pg);
    lay_run(pg, width);
    pg->need_style = 0;
    if (pg->hash[0]) {
        int y = wpage_anchor_y(pg, pg->hash);
        if (y >= 0) pg->scroll_to = y;
        pg->hash[0] = 0;
    }
}

void wpage_relayout_if_needed(wpage *pg, int width) {
    if (pg->need_style || pg->need_layout || pg->layout_w != width) wpage_layout(pg, width);
}

void wpage_tick(wpage *pg) { js_tick_timers(pg); }