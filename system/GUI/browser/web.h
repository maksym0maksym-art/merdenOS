#ifndef WEB_H
#define WEB_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

void *web_raw_alloc(uint32_t n);
void  web_raw_free(void *p);

typedef struct {
    uint8_t *base;
    uint32_t cap, used;
    int      overflow;
} warena;

int    wa_init(warena *a, uint32_t cap);
void   wa_free(warena *a);
void   wa_reset(warena *a);
void  *wa_alloc(warena *a, uint32_t n);
char  *wa_dup(warena *a, const char *s, int n);

int  w_len(const char *s);
int  w_eq(const char *a, const char *b);
int  w_ieq(const char *a, const char *b);
int  w_neq(const char *a, const char *b, int n);
int  w_nieq(const char *a, const char *b, int n);
int  w_lc(int c);
int  w_uc(int c);
int  w_isspace(int c);
int  w_isdigit(int c);
int  w_isalpha(int c);
int  w_find(const char *h, const char *needle);
int  w_itoa(int32_t v, char *out);
int32_t w_atoi(const char *s, int *consumed);
void w_scopy(char *dst, int sz, const char *src);
void w_scat(char *dst, int sz, const char *src);

/* web_svg.c: rasterize SVG text to ARGB pixels. ow and oh = requested size (0 = intrinsic), returns real size. */
uint32_t *svg_render(const char *src, int len, int *ow, int *oh);

int  web_cp_to_1251(uint32_t cp);
int  web_utf8_to_1251(const char *in, int n, char *out, int cap);

enum {
    TAG_OTHER = 0,
    TAG_HTML, TAG_HEAD, TAG_BODY, TAG_TITLE, TAG_STYLE, TAG_SCRIPT, TAG_META, TAG_LINK,
    TAG_DIV, TAG_P, TAG_SPAN, TAG_A, TAG_BR, TAG_HR, TAG_IMG, TAG_PRE,
    TAG_UL, TAG_OL, TAG_LI, TAG_TABLE, TAG_THEAD, TAG_TBODY, TAG_TFOOT, TAG_TR, TAG_TD, TAG_TH,
    TAG_BUTTON, TAG_INPUT, TAG_TEXTAREA, TAG_FORM, TAG_LABEL, TAG_SELECT, TAG_OPTION,
    TAG_H1, TAG_H2, TAG_H3, TAG_H4, TAG_H5, TAG_H6,
    TAG_B, TAG_I, TAG_U, TAG_CENTER, TAG_FONT, TAG_CODE,
    TAG_COUNT
};

typedef struct wattr {
    const char   *name;
    char         *val;
    struct wattr *next;
} wattr;

struct jsobj;

typedef struct wlistener {
    int                type;
    struct jsobj      *fn;
    struct wlistener  *next;
} wlistener;

enum { WEV_CLICK = 1, WEV_INPUT, WEV_CHANGE, WEV_KEYDOWN, WEV_SUBMIT, WEV_LOAD, WEV_FOCUS, WEV_BLUR, WEV_DOMREADY };

enum {
    D_INLINE = 0, D_BLOCK, D_NONE, D_INLINE_BLOCK, D_LIST_ITEM, D_FLEX, D_GRID,
    D_TABLE, D_TABLE_ROW, D_TABLE_CELL, D_TABLE_GROUP
};

#define W_AUTO     (-32768)
#define W_NONE     (-1)

typedef struct {
    int32_t  color;
    int32_t  bg;
    int16_t  font_px;
    uint8_t  bold, italic, underline, align;
    uint8_t  display, ws_pre, list_style, visible;
    uint8_t  box_border;
    uint8_t  radius;
    uint8_t  flex_dir, justify, align_items, flex_wrap;
    uint8_t  justify_items, inline_layout; /* 1 inline-flex, 2 inline-grid */
    uint8_t  text_transform;
    uint8_t  float_;
    uint8_t  collapse;
    int16_t  flex_grow, flex_shrink, flex_basis, flex_basis_pct, gap, row_gap;
    int16_t  grid_cols;
    int16_t  mt, mr, mb, ml;
    int16_t  pt, pr, pb, pl;
    int16_t  bw[4];
    int32_t  bc[4];
    int16_t  width, height, maxw, minw, minh;
    int16_t  width_pct, maxw_pct, height_pct;
    int16_t  line_h;
    int32_t  gcol[4];
    uint8_t  gn, gdir;
    uint8_t  opacity, strike;
    int16_t  sh_dx, sh_dy, sh_blur;
    int32_t  sh_col;
    uint8_t  sh_alpha;
    int32_t  backdrop;
    uint8_t  pos, abs_disp;     /* position: 0 static, 1 relative, 2 absolute, 3 fixed */
    int16_t  off[4];            /* top,right,bottom,left (W_AUTO = auto) */
    int16_t  off_pct[4];        /* percent form of the same, -1 if px */
} wstyle;

typedef struct wnode {
    uint8_t        kind;
    uint8_t        tag;
    uint8_t        flags;
    uint8_t        pad_;
    struct wnode  *parent, *first, *last, *next, *prev;
    char          *text;
    const char    *name;
    wattr         *attrs;
    wlistener     *listeners;
    struct jsobj  *js;
    wstyle         st;
    struct cssvar *css_vars;
    const char    *css_cached, *css_url;
    int32_t        ly;
    int32_t        box_item;
    int32_t        box_h;
    int32_t        bx, by, bw_, bh_;
    uint32_t      *img;
    int32_t        img_w, img_h;
    int32_t        caret;
} wnode;

#define WNF_HASH   1
#define WNF_FIXED  2

typedef struct wdecl {
    const char    *custom;
    int16_t        prop;
    uint8_t        imp;
    char          *val;
    struct wdecl  *next;
} wdecl;

typedef struct wsel {
    const char   *tag;
    const char   *id;
    const char   *cls[4];
    uint8_t       ncls;
    const char   *an[2], *av[2];
    uint8_t       aop[2];
    uint8_t       nattr;
    uint8_t       pseudo;
    uint16_t      states;
    int16_t       nth_a, nth_b;
    uint8_t       comb;
    struct wsel  *prev;
} wsel;

typedef struct wrule {
    wsel          *sel;
    wdecl         *decls;
    int32_t        key;
    int32_t        order;
    struct wrule  *next;
} wrule;

enum { WI_RECT = 0, WI_TEXT, WI_IMG, WI_CARET, WI_HIT, WI_LINE };

typedef struct {
    uint8_t   kind, bold, ul, px;
    int32_t   x, y, w, h;
    int32_t   color;
    const char *text;
    int32_t   len;
    wnode    *node;
    const uint32_t *img;
    int32_t   iw, ih;
} witem;

typedef struct {
    int  (*fetch)(void *user, const char *url, char *buf, int cap);
    void (*alert)(void *user, const char *msg);
    void (*log)(void *user, int level, const char *msg);
    uint32_t (*now_ms)(void *user);
    void  *user;
    uint32_t *(*load_image)(void *user, const char *url, int *w, int *h);
} webhost_t;

#define WEB_TIMERS 16

typedef struct wtimer {
    int            id;
    uint32_t       due;
    uint32_t       every;
    struct jsobj  *fn;
    int            used;
} wtimer;

typedef struct wpage {
    warena     doc, js, lay, css;
    wnode     *root, *html, *head, *body;
    char      *title;
    char       url[768];
    wrule     *rules, *rules_tail;
    wrule     *ua_rules, *ua_tail;
    int        nrules;

    witem     *items;
    int        nitems, capitems;
    int        doc_h, layout_w, viewport_h;
    int32_t    canvas_bg;
    int        need_style, need_layout;

    wnode     *focus;
    uint32_t   focus_t;
    webhost_t *host;
    struct jsrt *rt;

    char       nav_url[768];
    int        nav_pending;
    char       hash[64];
    int        scroll_to;

    wtimer     timers[WEB_TIMERS];
    int        next_timer;
    int        changed;
    int        js_errors;
    struct cssvar *vars;
    wrule    **match_buf;
} wpage;

wpage *wpage_new(webhost_t *host);
void   wpage_free(wpage *pg);
int    wpage_load(wpage *pg, const char *html, int len, const char *url);
void   wpage_layout(wpage *pg, int width);
void   wpage_viewport(wpage *pg, int width, int height);
void   wpage_relayout_if_needed(wpage *pg, int width);

typedef struct {
    void (*rect)(void *u, int x, int y, int w, int h, uint32_t color);
    void (*text)(void *u, int x, int y, const char *s, int n, uint32_t color);
    void (*text_px)(void *u, int x, int y, const char *s, int n,
                uint32_t color, int px, int bold);
    void (*image)(void *u, int x, int y, int w, int h, const uint32_t *px, int sw, int sh);
    void *user;
} web_gfx_t;

void wpage_paint(wpage *pg, const web_gfx_t *g, int ox, int oy, int vw, int vh, int scroll);
void web_draw_text_px(const web_gfx_t *g, int x, int y, const char *s, int n, uint32_t color, int px, int bold);
int  web_cell_w(int px);
int  web_line_h(int px);

int  wpage_click(wpage *pg, int x, int y);
int  wpage_key(wpage *pg, int code, int ctrl);
void wpage_tick(wpage *pg);
wnode *wpage_by_id(wpage *pg, const char *id);
int  wpage_anchor_y(wpage *pg, const char *name);
int  wpage_text_input_focused(wpage *pg);

int     html_parse(wpage *pg, const char *src, int len);
void    html_parse_fragment(wpage *pg, wnode *parent, const char *src);
wnode  *dom_new_elem(wpage *pg, const char *name);
wnode  *dom_new_text(wpage *pg, const char *text);
void    dom_append(wnode *parent, wnode *child);
void    dom_remove(wnode *n);
void    dom_clear_children(wnode *n);
const char *dom_attr(const wnode *n, const char *name);
void    dom_set_attr(wpage *pg, wnode *n, const char *name, const char *val);
extern char web_img_err[96];   /* short reason of the last failed image load (shown as alt text) */
void    dom_remove_attr(wnode *n, const char *name);
int     dom_tag_from_name(const char *name);
void    dom_text_content(const wnode *n, char *out, int cap);
int     dom_has_class(const wnode *n, const char *cls);
void    dom_serialize(const wnode *n, char *out, int cap);
wnode  *dom_find_id(wnode *root, const char *id);
void    web_resolve_url(const char *base, const char *rel, char *out, int sz);

void    css_parse(wpage *pg, const char *src, int len, int ua);
void    css_cascade(wpage *pg);
int     css_match_simple(wnode *n, const char *selector_text, wpage *pg);
void    css_apply_inline_prop(wnode *n, const char *prop, const char *val);
int     css_media_matches(wpage *pg, const char *query);
int     css_parse_color(const char *s, int32_t *out);

void    lay_run(wpage *pg, int width);
int     lay_nat_w(wpage *pg, wnode *n);

void    js_init(wpage *pg);
void    js_free(wpage *pg);
void    js_run_script(wpage *pg, const char *src, const char *where);
void    js_run_handlers(wpage *pg, wnode *target, int ev, int keycode);
int     js_has_handler(wnode *n);
void    js_fire_load(wpage *pg);
void    js_tick_timers(wpage *pg);
int     js_event_prevented(wpage *pg);
void    js_report(wpage *pg, int level, const char *msg);

#ifdef __cplusplus
}
#endif

#endif
