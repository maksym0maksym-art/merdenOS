#include <stdint.h>
#include "gui.h"
#include "../../kernel/headers/mouse.h"
#include "../../kernel/headers/framebuffer.h"
#include "../../kernel/headers/keyboard.h"
#include "../../kernel/headers/rtc.h"
#include "../../kernel/headers/acpi.h"
#include "../../kernel/headers/xhci.h"
#include "../../kernel/headers/i2c_dw.h"
#include "../../kernel/fonts/fonts.h"
#include "../../kernel/code/drivers/io.h"
#include "../../kernel/headers/png.h"
#include "../../kernel/headers/schluder.h"
#include "../../standarts_lib/charset.h"
#include "../../kernel/headers/klog.h"
#include "../../kernel/headers/memory.h"
#include "../../kernel/headers/bga.h"
#include "../../kernel/code/drivers/net/net.h"
#include "../../kernel/code/drivers/net/wifi.h"
#include "../../kernel/headers/intel_gpu.h"
#include "icons.h"
#include "theme.h"
extern int tp_swipe_pop(void);

#define GUI_MAX_W 1920
#define GUI_MAX_H 1080
#define BORDER    2
#define WIN_R     8
#define MIN_W     220
#define MIN_H     100
#define GRIP      16
#define TASK_X0   100
#define TASK_W    140

#define TB_CTX_W   150
#define TB_CTX_ROW 30
#define TB_CTX_H   (TB_CTX_ROW * 4)

static int tb_ctx_open;
static int tb_ctx_y;
static int tb_ctx_x;

#ifndef GUI_ANIMATIONS
/* 1 — увімкнути write-combining фреймбуфера через MTRR (якщо на залізі щось ламається — постав 0) */
#define GUI_FB_WRITE_COMBINING 1

#define GUI_ANIMATIONS 1
#endif
#ifndef GUI_ANIM_MS
#define GUI_ANIM_MS 170
#endif

#ifndef GUI_WS_MOVE_FOLLOW
#define GUI_WS_MOVE_FOLLOW 0
#endif
#define WS_CELL_W (UI_FW + 12)

#ifndef GUI_WS_ANIM_MS
#define GUI_WS_ANIM_MS 240
#endif
#ifndef GUI_WS_SWIPE_INVERT
#define GUI_WS_SWIPE_INVERT 0
#endif

#define GUI_TASKBAR_W 58

#ifndef GUI_FOCUS_FOLLOWS_MOUSE
#define GUI_FOCUS_FOLLOWS_MOUSE 1
#endif

#ifndef GUI_DRAG_FLOAT_PX
#define GUI_DRAG_FLOAT_PX 12
#endif

#define C_DESKTOP    0x1E3A5F
/* кольори беруться з активної теми (theme.c) — перемикається на льоту з Settings */
#define C_TASKBAR    (g_theme->panel)
#define C_TASKLINE   (g_theme->line)
#define C_TASKTEXT   (g_theme->text)
#define C_BORDER     (g_theme->accent)
#define C_BORDER_OFF (g_theme->accent_off)
#define C_TITLE_ON   (g_theme->title_on)
#define C_TITLE_OFF  (g_theme->title_off)
#define C_TITLETEXT  (g_theme->title_text)
#define C_TASKDIM    (g_theme->dim)
#define C_ONACCENT   (g_theme->on_accent)
#define C_CLIENT     0xEDEDED
#define C_CLOSE      0xC0392B
#define C_TBTN       0x3C5FA8
#define C_BTN_FACE   0xD4D0C8
#define C_BTN_LIGHT  0xFFFFFF
#define C_BTN_DARK   0x808080
#define C_BTN_TEXT   0x000000

#define START_ICON_W 28
#define START_ICON_H 16
#define START_ICON_CW 26   /* реальна ширина малюнка */
#define START_ICON_CH 15   /* реальна висота малюнка */
#define START_ICON_SCALE 2

// #define TASKBAR_TOP 1

static gui_taskbar_position_t taskbar_position = GUI_TASKBAR_POS_TOP;

#define TB_PAD      3
#define TB_BTN_H    36
#define START_X     6

#define FLAG_W  30
#define FLAG_H  20
#define CLOCK_W (UI_FW * 5)
#define CLOCK_X() (W - CLOCK_W - 6)
#define FLAG_X()  (CLOCK_X() - 10 - FLAG_W)
#define NET_W     22
#define NET_X()   (FLAG_X() - 8 - NET_W)

static const char start_icon[START_ICON_H][START_ICON_W + 1] = {
    "              ..          ",
    "        .......           ",
    "      #+=##@#             ",
    "    ##*####               ",
    "   ##%####%         ---   ",
    "  ***####@  ##    ####==  ",
    "  **###################=* ",
    "     @######%%##########=+",
    "        @##    #@ ######+=",
    "       ###########   ###+*",
    "           ####  %@   @#++",
    "*#*#@   #######        #+*",
    " ***###########        ++ ",
    "   *+++#########       *  ",
    "       +++++++++          "
};

static uint32_t start_icon_color(char c)
{
    switch (c)
    {
        case '.': return 0xEBEBEB;
        case '+': return 0xBEBEBE;
        case '=': return 0x969696;
        case '*': return 0x737373;
        case '#': return 0x4B4B4B;
        case '%': return 0x2D2D2D;
        case '@': return 0x141414;
        case '-': return 0xD2D2D2;

        default:  return 0;
    }
}

static void gfx_fill(int x, int y, int w, int h, uint32_t color);
static void gfx_span_a(int x, int y, int w, uint32_t c, int a);
static void gfx_flag_ua(int x, int y, int w, int h);
static void gfx_flag_us(int x, int y, int w, int h);

typedef struct { int x, y, w, h; } rect_t;

typedef struct {
    uint8_t  used;
    int      x, y, w, h;
    const char *text;
    uint32_t color;
    gui_click_fn fn;
    void    *ctx;
} widget_t;

struct gui_window {
    int  used;
    int icon;
    int  x, y, w, h;
    const char *title;
    int  minimized, maximized, resizable;
    int  ctl_open;                  /* 1: праворуч у заголовку розкриті кнопки  -  []  x */
    int  rx, ry, rw, rh;
    int  floating;
    int  alpha;
    int  fx, fy, fw, fh;

    int  anim;
    int  anim_new;
    int  pend_rs;
    int  dragging;
    int  ws;
    int  sx, sy, sw, sh;
    int  tx, ty, tw, th;
    uint64_t at0;
    const gui_ops_t *ops;
    void *ctx;
    int  nwidgets;
    widget_t widgets[GUI_MAX_WIDGETS];
};

#define W_BUTTON 1
#define W_LABEL  2

/* Буфери виділяються під реальну роздільність у gui_init (раніше — статично під 1920x1080: 16 МіБ у .bss). */
static uint32_t *back;
static uint32_t *wall;
static uint32_t  buf_px;
static int      xmap[GUI_MAX_W];
static int      have_wall;
static int      W, H;
static const uint8_t *wp_data;   /* шпалери запам'ятовуємо, щоб перемалювати їх після зміни роздільності */
static uint32_t wp_size;
static int pend_w, pend_h;       /* відкладений запит на зміну роздільності */

static rect_t clip;

#define MAX_RECTS 8
static rect_t rr[MAX_RECTS]; static int nrr;
static rect_t fr[MAX_RECTS]; static int nfr;

#ifdef GUI_STATS
static unsigned long stat_render_px, stat_flip_px;
#endif

static void flush(void);
static void flip(rect_t r);
static int kbd_poll(gui_key_t *out);
static void sel_end(void);

static gui_window_t pool[GUI_MAX_WINDOWS];
static gui_window_t *order[GUI_MAX_WINDOWS];
static int norder;

static gui_window_t *tiles[GUI_MAX_WINDOWS];
static int ntiles;

static gui_window_t *drag_win;
static gui_window_t *cap_win;
static int cap_lx, cap_ly;
static int drag_dx, drag_dy;
static gui_window_t *drop_target;
static int fm_x = -1, fm_y = -1;
static int drag_px, drag_py;
static gui_window_t *size_win;
static int size_mx, size_my, size_w, size_h;
static gui_window_t *press_win;
static widget_t *press_btn;

/* виділення рамкою по робочому столу */
static int sel_pending, sel_active;
static int sel_ax, sel_ay, sel_bx, sel_by;
#define SEL_FILL      0x4A90D9
#define SEL_EDGE      0x8CC4FF
#define SEL_ALPHA     70
#define SEL_THRESHOLD 4

static int  quit_flag;
static void (*launcher)(void);
static int start_open;

static char     clock_txt[8];
static uint32_t ticks;

static int k_shift, k_ctrl, k_alt, k_caps, k_e0;
static int k_super, k_super_used;

static int imin(int a, int b) { return a < b ? a : b; }
static int imax(int a, int b) { return a > b ? a : b; }
static int iabs(int a) { return a < 0 ? -a : a; }

static int win_tiled(const gui_window_t *w) { return GUI_TILING && !w->floating; }

static int cur_ws;
static int win_visible(const gui_window_t *w) { return w->used && !w->minimized && w->ws == cur_ws; }

static int      ws_anim;
static int      ws_from;
static int      ws_dir;
static int      ws_off;
static uint64_t ws_t0;

/*
static int taskbar_y(void)  { return TASKBAR_TOP ? 0 : H - GUI_TASKBAR_H; }
static int desk_y0(void)    { return TASKBAR_TOP ? GUI_TASKBAR_H : 0; }
static int desk_y1(void)    { return TASKBAR_TOP ? H : H - GUI_TASKBAR_H; }
static int desk_h(void)     { return desk_y1() - desk_y0(); }
*/

static int taskbar_x(void)
{
    return taskbar_position == GUI_TASKBAR_POS_LEFT
        ? 0
        : taskbar_position == GUI_TASKBAR_POS_RIGHT
        ? W - GUI_TASKBAR_W
        : 0;
}

static int taskbar_y(void)
{
    return taskbar_position == GUI_TASKBAR_POS_TOP
        ? 0
        : taskbar_position == GUI_TASKBAR_POS_BOTTOM
        ? H - GUI_TASKBAR_H
        : 0;
}

static int taskbar_w(void)
{
    return (taskbar_position == GUI_TASKBAR_POS_LEFT ||
            taskbar_position == GUI_TASKBAR_POS_RIGHT)
        ? GUI_TASKBAR_W : W;
}

static int taskbar_h(void)
{
    return (taskbar_position == GUI_TASKBAR_POS_LEFT ||
            taskbar_position == GUI_TASKBAR_POS_RIGHT)
        ? H : GUI_TASKBAR_H;
}

static int desk_x0(void)
{
    return taskbar_position == GUI_TASKBAR_POS_LEFT ? GUI_TASKBAR_W : 0;
}

static int desk_x1(void)
{
    return taskbar_position == GUI_TASKBAR_POS_RIGHT ? W - GUI_TASKBAR_W : W;
}

static int desk_w(void) { return desk_x1() - desk_x0(); }

static int desk_y0(void)
{
    return taskbar_position == GUI_TASKBAR_POS_TOP ? GUI_TASKBAR_H : 0;
}

static int desk_y1(void)
{
    return taskbar_position == GUI_TASKBAR_POS_BOTTOM ? H - GUI_TASKBAR_H : H;
}

static int desk_h(void) { return desk_y1() - desk_y0(); }

static int taskbar_vertical(void)
{
    return taskbar_position == GUI_TASKBAR_POS_LEFT ||
           taskbar_position == GUI_TASKBAR_POS_RIGHT;
}

static int taskbar_contains(int x, int y)
{
    return x >= taskbar_x() && y >= taskbar_y() &&
           x < taskbar_x() + taskbar_w() && y < taskbar_y() + taskbar_h();
}

static int rect_clip_screen(rect_t *r) {
    int x0 = imax(r->x, 0), y0 = imax(r->y, 0);
    int x1 = imin(r->x + r->w, W), y1 = imin(r->y + r->h, H);
    if (x1 <= x0 || y1 <= y0) return 0;
    r->x = x0; r->y = y0; r->w = x1 - x0; r->h = y1 - y0;
    return 1;
}

static int in_rect(int px, int py, int x, int y, int w, int h) {
    return px >= x && py >= y && px < x + w && py < y + h;
}

static int rect_overlap(const rect_t *a, const rect_t *b) {
    return a->x < b->x + b->w && b->x < a->x + a->w && a->y < b->y + b->h && b->y < a->y + a->h;
}

static void rect_union(rect_t *a, const rect_t *b) {
    int x0 = imin(a->x, b->x), y0 = imin(a->y, b->y);
    int x1 = imax(a->x + a->w, b->x + b->w), y1 = imax(a->y + a->h, b->y + b->h);
    a->x = x0; a->y = y0; a->w = x1 - x0; a->h = y1 - y0;
}

static void list_add(rect_t *list, int *n, rect_t r) {
    for (;;) {
        int merged = 0;
        for (int i = 0; i < *n; i++) {
            if (rect_overlap(&list[i], &r)) {
                rect_union(&r, &list[i]);
                list[i] = list[--(*n)];
                merged = 1;
                break;
            }
        }
        if (!merged) break;
    }
    if (*n >= MAX_RECTS) {
        for (int i = 0; i < *n; i++) rect_union(&r, &list[i]);
        *n = 0;
    }
    list[(*n)++] = r;
}

void gui_invalidate_rect(int x, int y, int w, int h) {
    rect_t r = { x, y, w, h };
    if (!rect_clip_screen(&r)) return;
    list_add(rr, &nrr, r);
}

static void add_render_minus(rect_t a, rect_t hole) {
    if (!rect_overlap(&a, &hole)) { list_add(rr, &nrr, a); return; }
    int ax1 = a.x + a.w, ay1 = a.y + a.h;
    int hx0 = imax(a.x, hole.x), hy0 = imax(a.y, hole.y);
    int hx1 = imin(ax1, hole.x + hole.w), hy1 = imin(ay1, hole.y + hole.h);
    if (hy0 > a.y)  { rect_t q = { a.x, a.y, a.w, hy0 - a.y };       list_add(rr, &nrr, q); }
    if (hy1 < ay1)  { rect_t q = { a.x, hy1, a.w, ay1 - hy1 };       list_add(rr, &nrr, q); }
    if (hx0 > a.x)  { rect_t q = { a.x, hy0, hx0 - a.x, hy1 - hy0 }; list_add(rr, &nrr, q); }
    if (hx1 < ax1)  { rect_t q = { hx1, hy0, ax1 - hx1, hy1 - hy0 }; list_add(rr, &nrr, q); }
}

void gui_invalidate_all(void) { gui_invalidate_rect(0, 0, W, H); }

void gui_window_invalidate(gui_window_t *win) {
    if (win && win->used) gui_invalidate_rect(win->x, win->y, win->w, win->h);
}

void gui_window_client(const gui_window_t *win, int *x, int *y, int *cw, int *ch) {
    if (x)  *x  = win->x + BORDER;
    if (y)  *y  = win->y + BORDER + GUI_TITLE_H;
    if (cw) *cw = win->w - 2 * BORDER;
    if (ch) *ch = win->h - 2 * BORDER - GUI_TITLE_H;
}

void gui_window_invalidate_client(gui_window_t *win) {
    if (!win || !win_visible(win)) return;
    int x, y, cw, ch;
    gui_window_client(win, &x, &y, &cw, &ch);
    gui_invalidate_rect(x, y, cw, ch);
}

static void inv_taskbar(void) { gui_invalidate_rect(taskbar_x(), taskbar_y(), taskbar_w(), taskbar_h()); }

static inline void fill_row(uint32_t *d, uint32_t c, int n) {
    __asm__ volatile ("cld; rep stosl" : "+D"(d), "+c"(n) : "a"(c) : "memory");
}

static void gfx_fill(int x, int y, int w, int h, uint32_t c) {
    int x0 = imax(x, clip.x), y0 = imax(y, clip.y);
    int x1 = imin(x + w, clip.x + clip.w), y1 = imin(y + h, clip.y + clip.h);
    if (x1 <= x0 || y1 <= y0) return;
    for (int py = y0; py < y1; py++) fill_row(&back[py * W + x0], c, x1 - x0);
}

static const char rose_px[18][17] = {
    "                ",
    "     rrrrrr     ",
    "   rrRRRRRRrr   ",
    "  rRRhhRRRRRRr  ",
    "  rRhRRrrRRRRr  ",
    "  rRRRrRRrRRRr  ",
    "  rRRRrRhRrRRr  ",
    "  rRRRRrrRRRRr  ",
    "   rRRRRRRRRr   ",
    "    rrRRRRrr    ",
    "      rggr      ",
    "       gg       ",
    "   gG  gg  Gg   ",
    "  gGGG gg GGGg  ",
    "  gGGGGggGGGGg  ",
    "   gGGGggGGGg   ",
    "     ggggg      ",
    "       gg       ",
};

static uint32_t rose_color(char c) {
    switch (c) {
    case 'R': return 0xD81E2B;
    case 'r': return 0x8E0F1C;
    case 'h': return 0xF26A74;
    case 'G': return 0x2FA045;
    case 'g': return 0x1B642A;
    default:  return 0;
    }
}

static void gfx_rose_half(int x, int y, int half) {
    if (x + UI_FW <= clip.x || x >= clip.x + clip.w || y + UI_FH <= clip.y || y >= clip.y + clip.h) return;
    /* оригінал 8x18 на половину; кожен піксель масштабуємо до UI_FW/8 x UI_FH/18 */
    for (int row = 0; row < 18; row++) {
        int y0 = row * UI_FH / 18, y1 = (row + 1) * UI_FH / 18;
        for (int col = 0; col < 8; col++) {
            char c = rose_px[row][half * 8 + col];
            if (c == ' ') continue;
            int x0 = col * UI_FW / 8, x1 = (col + 1) * UI_FW / 8;
            gfx_fill(x + x0, y + y0, x1 - x0, y1 - y0, rose_color(c));
        }
    }
}

static void gfx_box_glyph(int x, int y, char ch, uint32_t fg) {
    if (x + UI_FW <= clip.x || x >= clip.x + clip.w || y + UI_FH <= clip.y || y >= clip.y + clip.h) return;
    int t  = 2 * UI_FW / 8;          /* товщина лінії */
    int my = UI_FH * 8 / 18;         /* рівень горизонталі */
    int vx = 3 * UI_FW / 8;          /* позиція вертикалі */
    if (ch == GUI_CH_BOX_H) {
        gfx_fill(x, y + my, UI_FW, t, fg);
    } else if (ch == GUI_CH_BOX_TL) {
        gfx_fill(x + vx, y + my, UI_FW - vx, t, fg);
        gfx_fill(x + vx, y + my, t, UI_FH - my, fg);
    } else {
        gfx_fill(x + vx, y + my, UI_FW - vx, t, fg);
        gfx_fill(x + vx, y, t, my + t, fg);
    }
}

#ifndef GUI_CH_FLAGS_US
#define GUI_CH_FLAGS_US 0x82
#endif

static void gfx_char_f(const gui_font_t *f, int x, int y, unsigned char ch, uint32_t fg) {
    if (x + f->w <= clip.x || x >= clip.x + clip.w || y + f->h <= clip.y || y >= clip.y + clip.h) return;
    int r0 = imax(0, clip.y - y), r1 = imin(f->h, clip.y + clip.h - y);
    int c0 = imax(0, clip.x - x), c1 = imin(f->w, clip.x + clip.w - x);

    if (f->aa) {                                   /* згладжений: змішуємо з тим, що вже намальовано */
        const uint8_t *g = f->data + (int)ch * f->w * f->h;
        uint32_t fr = (fg >> 16) & 255, fgc = (fg >> 8) & 255, fb = fg & 255;
        for (int row = r0; row < r1; row++) {
            const uint8_t *ga = g + row * f->w;
            uint32_t *p = &back[(y + row) * W + x];
            for (int col = c0; col < c1; col++) {
                uint32_t a = ga[col];
                if (!a) continue;
                if (a >= 250) { p[col] = fg; continue; }
                a += a >> 7;                       /* 0..255 -> 0..256 */
                uint32_t d = p[col], ia = 256 - a;
                uint32_t rr = (fr  * a + ((d >> 16) & 255) * ia) >> 8;
                uint32_t gg = (fgc * a + ((d >> 8)  & 255) * ia) >> 8;
                uint32_t bb = (fb  * a + ( d        & 255) * ia) >> 8;
                p[col] = (rr << 16) | (gg << 8) | bb;
            }
        }
        return;
    }

    const uint8_t *g = f->data + (int)ch * f->h * f->bpr;
    for (int row = r0; row < r1; row++) {
        const uint8_t *rb = g + row * f->bpr;
        uint32_t *p = &back[(y + row) * W + x];
        for (int col = c0; col < c1; col++)
            if (rb[col >> 3] & (0x80 >> (col & 7))) p[col] = fg;
    }
}

static void gfx_char(int x, int y, char ch, uint32_t fg) {
    if (ch == GUI_CH_ROSE_L) { gfx_rose_half(x, y, 0); return; }
    if (ch == GUI_CH_ROSE_R) { gfx_rose_half(x, y, 1); return; }
    if (ch == GUI_CH_FLAGS_UA) { gfx_flag_ua(x, y + (UI_FH - 14) / 2, 16, 14); return; }
    if (ch == GUI_CH_FLAGS_US) { gfx_flag_us(x, y + (UI_FH - 14) / 2, 16, 14); return; }
    if (ch == GUI_CH_BOX_TL || ch == GUI_CH_BOX_H || ch == GUI_CH_BOX_BL) { gfx_box_glyph(x, y, ch, fg); return; }
    gfx_char_f(gui_font_get(UI_FONT), x, y, (unsigned char)ch, fg);
}

static int gui_strlen(const char *s) { int n = 0; while (s[n]) n++; return n; }

static void gfx_text(int x, int y, const char *s, uint32_t fg) {
    for (; *s; s++, x += UI_FW) gfx_char(x, y, *s, fg);
}

/* Текст довільним шрифтом. Ширина рядка = gui_strlen(s) * gui_font_w(id). */
void gui_draw_char_font(int x, int y, char ch, uint32_t color, int font_id) {
    gfx_char_f(gui_font_get(font_id), x, y, (unsigned char)ch, color);
}

static uint8_t font_coverage(const gui_font_t *f,
                             const uint8_t *glyph, int x, int y)
{
    if (f->aa)
        return glyph[y * f->w + x];

    const uint8_t *row = glyph + y * f->bpr;
    return (row[x >> 3] & (0x80 >> (x & 7))) ? 255 : 0;
}

static uint8_t font_coverage_scaled(const gui_font_t *f,
                                    const uint8_t *glyph,
                                    int x, int y, int out_w, int out_h)
{
    /* Координати у форматі 8.8, із вибіркою по центру вихідного пікселя. */
    int fx = ((2 * x + 1) * f->w * 128) / out_w - 128;
    int fy = ((2 * y + 1) * f->h * 128) / out_h - 128;
    int max_x = (f->w - 1) << 8;
    int max_y = (f->h - 1) << 8;

    if (fx < 0) fx = 0;
    if (fy < 0) fy = 0;
    if (fx > max_x) fx = max_x;
    if (fy > max_y) fy = max_y;

    int x0 = fx >> 8, y0 = fy >> 8;
    int x1 = x0 + 1 < f->w ? x0 + 1 : x0;
    int y1 = y0 + 1 < f->h ? y0 + 1 : y0;
    int wx = fx & 255, wy = fy & 255;

    int a00 = font_coverage(f, glyph, x0, y0);
    int a10 = font_coverage(f, glyph, x1, y0);
    int a01 = font_coverage(f, glyph, x0, y1);
    int a11 = font_coverage(f, glyph, x1, y1);

    int top = (a00 * (256 - wx) + a10 * wx + 128) >> 8;
    int bot = (a01 * (256 - wx) + a11 * wx + 128) >> 8;
    return (uint8_t)((top * (256 - wy) + bot * wy + 128) >> 8);
}

void gui_draw_char_font_scaled(int x, int y, char ch, uint32_t color,
                               int font_id, int out_w, int out_h)
{
    const gui_font_t *f = gui_font_get(font_id);
    if (out_w <= 0 || out_h <= 0) return;

    if (x + out_w <= clip.x || x >= clip.x + clip.w ||
        y + out_h <= clip.y || y >= clip.y + clip.h)
        return;

    const uint8_t *glyph =
        f->data + (int)(uint8_t)ch * f->h * f->bpr;

    int x0 = x > clip.x ? x : clip.x;
    int y0 = y > clip.y ? y : clip.y;
    int x1 = x + out_w < clip.x + clip.w ? x + out_w : clip.x + clip.w;
    int y1 = y + out_h < clip.y + clip.h ? y + out_h : clip.y + clip.h;

    uint32_t fr = (color >> 16) & 255;
    uint32_t fg = (color >> 8) & 255;
    uint32_t fb = color & 255;

    for (int py = y0; py < y1; py++) {
        uint32_t *dst = &back[py * W];
        int sy = py - y;

        for (int px = x0; px < x1; px++) {
            int sx = px - x;
            uint32_t a = font_coverage_scaled(f, glyph, sx, sy, out_w, out_h);
            if (!a) continue;

            uint32_t d = dst[px];
            uint32_t ia = 255 - a;

            uint32_t r = (fr * a + ((d >> 16) & 255) * ia + 127) / 255;
            uint32_t g = (fg * a + ((d >> 8) & 255) * ia + 127) / 255;
            uint32_t b = (fb * a + (d & 255) * ia + 127) / 255;

            dst[px] = (r << 16) | (g << 8) | b;
        }
    }
}

void gui_draw_text_font(int x, int y, const char *s, uint32_t color, int font_id) {
    const gui_font_t *f = gui_font_get(font_id);
    for (; *s; s++, x += f->w) gfx_char_f(f, x, y, (unsigned char)*s, color);
}

int gui_text_width_font(const char *s, int font_id) {
    return gui_strlen(s) * gui_font_get(font_id)->w;
}

static void gfx_bevel(int x, int y, int w, int h, uint32_t tl, uint32_t br) {
    gfx_fill(x, y, w, 1, tl);
    gfx_fill(x, y, 1, h, tl);
    gfx_fill(x, y + h - 1, w, 1, br);
    gfx_fill(x + w - 1, y, 1, h, br);
}

void gui_draw_rect(int x, int y, int w, int h, uint32_t color)   { gfx_fill(x, y, w, h, color); }
void gui_draw_image(int x, int y, int w, int h, const uint32_t *src, int sw, int sh) {
    if (!src || w <= 0 || h <= 0 || sw <= 0 || sh <= 0) return;
    int x0 = imax(x, clip.x), y0 = imax(y, clip.y);
    int x1 = imin(x + w, clip.x + clip.w), y1 = imin(y + h, clip.y + clip.h);
    if (x1 <= x0 || y1 <= y0) return;

    for (int py = y0; py < y1; py++) {
        const uint32_t *srow = src + (uint32_t)(((py - y) * sh) / h) * (uint32_t)sw;
        uint32_t *drow = &back[py * W];
        for (int px = x0; px < x1; px++) {
            uint32_t s = srow[((px - x) * sw) / w];
            uint32_t a = s >> 24;
            if (a == 255u) {
                drow[px] = s & 0x00FFFFFFu;
            } else if (a) {
                uint32_t b = drow[px];
                uint32_t r  = (((s >> 16) & 255u) * a + ((b >> 16) & 255u) * (255u - a) + 127u) / 255u;
                uint32_t g  = (((s >> 8)  & 255u) * a + ((b >> 8)  & 255u) * (255u - a) + 127u) / 255u;
                uint32_t bl = ((s & 255u) * a + (b & 255u) * (255u - a) + 127u) / 255u;
                drow[px] = (r << 16) | (g << 8) | bl;
            }
        }
    }
}

void gui_get_clip(int *x, int *y, int *w, int *h) {
    if (x) *x = clip.x;
    if (y) *y = clip.y;
    if (w) *w = clip.w;
    if (h) *h = clip.h;
}
void gui_draw_char(int x, int y, char ch, uint32_t color)        { gfx_char(x, y, ch, color); }
void gui_draw_text(int x, int y, const char *s, uint32_t color)  { gfx_text(x, y, s, color); }

static inline void copy_row(uint32_t *d, const uint32_t *s, int n) {
    __asm__ volatile ("cld; rep movsl" : "+D"(d), "+S"(s), "+c"(n) :: "memory");
}

static void gfx_blit_wall(void) {
    int x0 = imax(clip.x, desk_x0()), x1 = imin(clip.x + clip.w, desk_x1());
    int y0 = imax(clip.y, desk_y0()), y1 = imin(clip.y + clip.h, desk_y1());
    if (x1 <= x0 || y1 <= y0) return;
    for (int y = y0; y < y1; y++)
        copy_row(&back[y * W + x0], &wall[y * W + x0], x1 - x0);
}

static gui_window_t *active_window(void) {
    for (int i = norder - 1; i >= 0; i--)
        if (win_visible(order[i])) return order[i];
    return 0;
}

static void win_client_size(const gui_window_t *win, int *cw, int *ch) {
    int w = win->anim ? win->tw : win->w;
    int h = win->anim ? win->th : win->h;
    *cw = w - 2 * BORDER;
    *ch = h - 2 * BORDER - GUI_TITLE_H;
}

static void notify_resize(gui_window_t *win) {
    if (win->ops && win->ops->resize) {
        int cw, ch;
        win_client_size(win, &cw, &ch);
        win->ops->resize(win, cw, ch, win->ctx);
    }
}

static void reset_interaction(gui_window_t *win) {
    win->dragging = 0;
    if (drop_target) { gui_window_invalidate(drop_target); drop_target = 0; }
    if (drag_win == win) drag_win = 0;
    if (size_win == win) size_win = 0;
    if (cap_win == win) cap_win = 0;
    if (press_win == win) { press_win = 0; press_btn = 0; }
}

static uint64_t anim_now(void) { return i2c_now(); }

static int anim_progress_ms(uint64_t t0, int ms) {
    uint32_t cpms = i2c_cycles_per_ms();
    if (!cpms) cpms = 2000000u;
    uint64_t dur = (uint64_t)ms * cpms;
    uint64_t e = anim_now() - t0;
    if (dur == 0 || e >= dur) return 256;
    while (dur > 0xFFFFFull) { dur >>= 1; e >>= 1; }
    if (dur == 0) return 256;
    return (int)(((uint32_t)e * 256u) / (uint32_t)dur);
}

static int anim_progress(uint64_t t0) { return anim_progress_ms(t0, GUI_ANIM_MS); }

static int anim_ease(int p) {
    int q = 256 - p;
    return 256 - (q * q * q) / 65536;
}

static int anim_lerp(int a, int b, int e) { return a + (((b - a) * e) >> 8); }

static void anim_step(void) {
    if (ws_anim) {
        int p = anim_progress_ms(ws_t0, GUI_WS_ANIM_MS);
        if (p >= 256) { ws_anim = 0; ws_off = 0; }
        else          ws_off = (W * anim_ease(p)) >> 8;
        gui_invalidate_rect(0, desk_y0(), W, desk_h());
    }

    for (int i = 0; i < GUI_MAX_WINDOWS; i++) {
        gui_window_t *w = &pool[i];
        if (!w->used || !w->anim) continue;

        int p = anim_progress(w->at0);
        int nx, ny, nw, nh;
        if (p >= 256) {
            nx = w->tx; ny = w->ty; nw = w->tw; nh = w->th;
        } else {
            int e = anim_ease(p);
            nx = anim_lerp(w->sx, w->tx, e);
            ny = anim_lerp(w->sy, w->ty, e);
            nw = anim_lerp(w->sw, w->tw, e);
            nh = anim_lerp(w->sh, w->th, e);
        }

        if (nx != w->x || ny != w->y || nw != w->w || nh != w->h) {
            gui_window_invalidate(w);
            w->x = nx; w->y = ny; w->w = nw; w->h = nh;
            gui_window_invalidate(w);
        }

        if (p >= 256) {
            w->anim = 0;
            if (w->pend_rs) { w->pend_rs = 0; notify_resize(w); }
        }
    }
}

static void tile_set(gui_window_t *w, int x, int y, int ww, int hh) {
    int isnew = w->anim_new;
    w->anim_new = 0;
    if (w->dragging) return;

    int cx = w->anim ? w->tx : w->x, cy = w->anim ? w->ty : w->y;
    int cw = w->anim ? w->tw : w->w, ch = w->anim ? w->th : w->h;
    if (!isnew && cx == x && cy == y && cw == ww && ch == hh) return;

    int resized = (cw != ww || ch != hh) || isnew;

    if (!GUI_ANIMATIONS || w->minimized || w->ws != cur_ws) {
        gui_window_invalidate(w);
        w->anim = 0; w->pend_rs = 0;
        w->x = x; w->y = y; w->w = ww; w->h = hh;
        gui_window_invalidate(w);
        if (resized) notify_resize(w);
        return;
    }

    gui_window_invalidate(w);
    if (isnew) {
        int dx = ww / 14, dy = hh / 14;
        w->x = x + dx; w->y = y + dy; w->w = ww - 2 * dx; w->h = hh - 2 * dy;
    }
    w->sx = w->x; w->sy = w->y; w->sw = w->w; w->sh = w->h;
    w->tx = x;    w->ty = y;    w->tw = ww;   w->th = hh;
    w->at0 = anim_now();
    w->anim = 1;
    if (resized) w->pend_rs = 1;
    gui_window_invalidate(w);
}

static void tile_add(gui_window_t *w) {
    if (ntiles < GUI_MAX_WINDOWS) tiles[ntiles++] = w;
}

static void tile_remove(gui_window_t *w) {
    int j = 0;
    for (int i = 0; i < ntiles; i++)
        if (tiles[i] != w) tiles[j++] = tiles[i];
    ntiles = j;
}

static void tile_layout_ws(int ws) {
    if (!GUI_TILING) return;

    gui_window_t *list[GUI_MAX_WINDOWS];
    int n = 0, j = 0;
    for (int i = 0; i < ntiles; i++) {
        gui_window_t *w = tiles[i];
        if (!w->used) continue;
        tiles[j++] = w;
        if (w->minimized || w->floating || w->ws != ws) continue;
        list[n++] = w;
    }
    ntiles = j;

    int ax = desk_x0() + GUI_TILE_OUT, ay = desk_y0() + GUI_TILE_OUT;
    int aw = desk_w() - 2 * GUI_TILE_OUT, ah = desk_h() - 2 * GUI_TILE_OUT;
    if (aw < MIN_W) aw = MIN_W;
    if (ah < MIN_H) ah = MIN_H;
    int fx = ax, fy = ay, fw = aw, fh = ah;

    int nm = 0;
    for (int i = 0; i < n; i++) if (!list[i]->maximized) nm++;

    int k = 0;
    for (int i = 0; i < n; i++) {
        gui_window_t *w = list[i];
        if (w->maximized) { tile_set(w, fx, fy, fw, fh); continue; }

        if (k == nm - 1) {
            tile_set(w, ax, ay, aw, ah);
        } else if ((k & 1) == 0) {
            int lw = (aw - GUI_TILE_GAP) / 2;
            if (lw < 1) lw = 1;
            tile_set(w, ax, ay, lw, ah);
            ax += lw + GUI_TILE_GAP;
            aw -= lw + GUI_TILE_GAP;
        } else {
            int th = (ah - GUI_TILE_GAP) / 2;
            if (th < 1) th = 1;
            tile_set(w, ax, ay, aw, th);
            ay += th + GUI_TILE_GAP;
            ah -= th + GUI_TILE_GAP;
        }
        k++;
    }
}

static void tile_layout(void) { tile_layout_ws(cur_ws); }

void gui_taskbar_set_position(gui_taskbar_position_t position)
{
    if (position != GUI_TASKBAR_POS_TOP &&
    position != GUI_TASKBAR_POS_BOTTOM &&
    position != GUI_TASKBAR_POS_LEFT &&
    position != GUI_TASKBAR_POS_RIGHT)
    return;

    if (taskbar_position == position)
        return;

    taskbar_position = position;

    /* Перераховуємо tiled-вікна */
    tile_layout();

    /* Оновлюємо maximized floating-вікна */
    for (int i = 0; i < GUI_MAX_WINDOWS; i++)
    {
        gui_window_t *win = &pool[i];

        if (!win->used || !win->maximized || win_tiled(win))
            continue;

        gui_window_invalidate(win);

        win->x = desk_x0();
        win->y = desk_y0();
        win->w = desk_w();
        win->h = desk_h();

        gui_window_invalidate(win);
        notify_resize(win);
    }

    /* Перемальовуємо весь робочий стіл */
    gui_invalidate_all();
}

static void tile_swap(gui_window_t *a, gui_window_t *b) {
    int ia = -1, ib = -1;
    for (int i = 0; i < ntiles; i++) {
        if (tiles[i] == a) ia = i;
        if (tiles[i] == b) ib = i;
    }
    if (ia < 0 || ib < 0) return;
    tiles[ia] = b;
    tiles[ib] = a;
    tile_layout();
}

static gui_window_t *tile_at(int x, int y, const gui_window_t *exclude) {
    for (int i = norder - 1; i >= 0; i--) {
        gui_window_t *w = order[i];
        if (w == exclude || !win_visible(w) || !win_tiled(w)) continue;
        if (in_rect(x, y, w->x, w->y, w->w, w->h)) return w;
    }
    return 0;
}

static void tile_drag_to(gui_window_t *win, int x, int y, int mx, int my) {
    int y0 = desk_y0(), y1 = desk_y1();
    if (x < desk_x0() + 40 - win->w) x = desk_x0() + 40 - win->w;
    if (x > desk_x1() - 40) x = desk_x1() - 40;
    if (y < y0) y = y0;
    if (y > y1 - GUI_TITLE_H) y = y1 - GUI_TITLE_H;
    if (x != win->x || y != win->y) {
        gui_window_invalidate(win);
        win->x = x; win->y = y;
        gui_window_invalidate(win);
    }
    gui_window_t *t = tile_at(mx, my, win);
    if (t != drop_target) {
        if (drop_target) gui_window_invalidate(drop_target);
        drop_target = t;
        if (t) gui_window_invalidate(t);
    }
}

int gui_workspace_current(void) { return cur_ws; }

void gui_workspace_switch(int ws) {
    if (ws < 0 || ws >= GUI_WORKSPACES || ws == cur_ws) return;

    sel_end();

    for (int i = 0; i < GUI_MAX_WINDOWS; i++) pool[i].dragging = 0;
    drag_win = size_win = cap_win = 0;
    press_win = 0; press_btn = 0;
    drop_target = 0;

    int from = cur_ws;
    cur_ws = ws;
    tile_layout();

    if (GUI_ANIMATIONS && GUI_WS_ANIM_MS > 0) {
        ws_from = from;
        ws_dir = ws > from ? 1 : -1;
        ws_off = 0;
        ws_t0 = anim_now();
        ws_anim = 1;
    } else {
        ws_anim = 0;
    }
    gui_invalidate_all();
}

void gui_workspace_step(int dir) {
    gui_workspace_switch(cur_ws + (dir > 0 ? 1 : -1));
}

void gui_window_move_to_workspace(gui_window_t *win, int ws) {
    if (!win || !win->used || ws < 0 || ws >= GUI_WORKSPACES || win->ws == ws) return;
    int old = win->ws;

    gui_window_invalidate(win);
    reset_interaction(win);
    win->ws = ws;
    tile_layout_ws(old);
    tile_layout_ws(ws);

    if (GUI_WS_MOVE_FOLLOW) {
        gui_workspace_switch(ws);
        gui_window_focus(win);
    } else {
        gui_window_t *a = active_window();
        if (a) gui_window_invalidate(a);
    }
    inv_taskbar();
}

void gui_window_focus(gui_window_t *win) {
    if (!win || !win->used) return;
    if (win->ws != cur_ws) gui_workspace_switch(win->ws);
    gui_window_t *prev = active_window();
    if (win->minimized) {
        win->minimized = 0;
        if (win_tiled(win)) win->anim_new = 1;
        gui_window_invalidate(win);
        if (win_tiled(win)) tile_layout();
        win->anim_new = 0;
    }

    int i = 0;
    while (i < norder && order[i] != win) i++;
    if (i == norder) return;
    for (; i < norder - 1; i++) order[i] = order[i + 1];
    order[norder - 1] = win;

    if (prev && prev != win) gui_window_invalidate(prev);
    gui_window_invalidate(win);
    inv_taskbar();
}

void gui_window_minimize(gui_window_t *win) {
    if (!win || !win->used || win->minimized) return;
    gui_window_invalidate(win);
    win->minimized = 1;
    win->anim = 0; win->pend_rs = 0;
    reset_interaction(win);
    if (win_tiled(win)) tile_layout();
    gui_window_t *a = active_window();
    if (a) gui_window_invalidate(a);
    inv_taskbar();
}

void gui_window_resize(gui_window_t *win, int w, int h) {
    if (!win || !win->used) return;
    if (win_tiled(win)) return;
    int max_w = desk_w(), max_h = desk_h();
    if (w < MIN_W) w = MIN_W;
    if (h < MIN_H) h = MIN_H;
    if (w > max_w) w = max_w;
    if (h > max_h) h = max_h;
    if (w == win->w && h == win->h) return;
    gui_window_invalidate(win);
    win->w = w; win->h = h;
    gui_window_invalidate(win);
    notify_resize(win);
}

void gui_window_toggle_maximize(gui_window_t *win) {
    if (!win || !win->used) return;

    if (win_tiled(win)) {
        win->maximized = !win->maximized;
        tile_layout();
        gui_window_invalidate(win);
        return;
    }

    gui_window_invalidate(win);
    if (!win->maximized) {
        win->rx = win->x; win->ry = win->y; win->rw = win->w; win->rh = win->h;
        win->x = desk_x0(); win->y = desk_y0(); win->w = desk_w(); win->h = desk_h();
        win->maximized = 1;
    } else {
        win->x = win->rx; win->y = win->ry; win->w = win->rw; win->h = win->rh;
        win->maximized = 0;
    }
    gui_window_invalidate(win);
    notify_resize(win);
}

void gui_window_set_resizable(gui_window_t *win, int resizable) {
    if (win) win->resizable = resizable ? 1 : 0;
}

void gui_window_set_floating(gui_window_t *win, int floating) {
    if (!win || !win->used) return;
    floating = floating ? 1 : 0;
    if (win->floating == floating) return;

    if (floating) {
        win->floating = 1;
        win->maximized = 0;
        win->dragging = 0;
        win->anim = 0; win->pend_rs = 0;
        gui_window_invalidate(win);
        int w = win->fw, h = win->fh;
        if (w < MIN_W) w = MIN_W;
        if (h < MIN_H) h = MIN_H;
        if (w > W) w = W;
        if (h > desk_h()) h = desk_h();
        int x = win->fx, y = win->fy;
        if (y < desk_y0()) y = desk_y0();
        if (y > desk_y1() - GUI_TITLE_H) y = desk_y1() - GUI_TITLE_H;
        if (x < 40 - w) x = 40 - w;
        if (x > W - 40) x = W - 40;
        win->x = x; win->y = y; win->w = w; win->h = h;
        gui_window_invalidate(win);
        notify_resize(win);
        tile_layout();
        gui_window_focus(win);
    } else {
        win->fx = win->x; win->fy = win->y; win->fw = win->w; win->fh = win->h;
        win->floating = 0;
        win->maximized = 0;
        tile_layout();
    }
}

static void gfx_flag_ua(int x, int y, int w, int h)
{
    int hh = h / 2;
    gfx_fill(x, y,      w, hh,     0x0057B7);
    gfx_fill(x, y + hh, w, h - hh, 0xFFD700);
    gfx_bevel(x, y, w, h, 0x808080, 0x404040);
}

static void gfx_flag_us(int x, int y, int w, int h)
{
    enum { STRIPES = 13 };
    for (int i = 0; i < STRIPES; ++i) {
        int y0 = (i * h) / STRIPES;
        int y1 = ((i + 1) * h) / STRIPES;
        gfx_fill(x, y + y0, w, y1 - y0, (i & 1) ? 0xFFFFFF : 0xBF0A30);
    }
    gfx_fill(x, y, (w * 2) / 5, (h * 7) / 13, 0x002868);
    gfx_bevel(x, y, w, h, 0x808080, 0x404040);
}

void gui_window_toggle_floating(gui_window_t *win) {
    if (win) gui_window_set_floating(win, !win->floating);
}

void gui_window_set_ops(gui_window_t *win, const gui_ops_t *ops, void *ctx) {
    if (!win) return;
    win->ops = ops;
    win->ctx = ctx;
    gui_window_invalidate(win);
    if (win->used && win_tiled(win)) notify_resize(win);
}

void gui_set_launcher(void (*fn)(void)) { launcher = fn; }
void gui_quit(void) { quit_flag = 1; }
static int client_x(const gui_window_t *w) { return w->x + BORDER; }
static int client_y(const gui_window_t *w) { return w->y + BORDER + GUI_TITLE_H; }

static void draw_button(const gui_window_t *win, const widget_t *b)
{
    int x = client_x(win) + b->x;
    int y = client_y(win) + b->y;

    int pressed = (b == press_btn && win == press_win);

    gfx_fill(x, y, b->w, b->h,
             pressed ? 0xD0D0D0 : C_BTN_FACE);

    int tw = UI_FW * gui_strlen(b->text);

    gfx_text(
        x + (b->w - tw) / 2,
        y + (b->h - UI_FH) / 2,
        b->text,
        C_BTN_TEXT
    );
}

static void draw_grip(const gui_window_t *win) {
    int xr = win->x + win->w - BORDER - 2, yb = win->y + win->h - BORDER - 2;
    for (int d = 4; d <= 12; d += 4)
        for (int t = 0; t <= d; t++) {
            gfx_fill(xr - t,     yb - d + t,     1, 1, C_BTN_DARK);
            gfx_fill(xr - t - 1, yb - d + t,     1, 1, C_BTN_LIGHT);
        }
}

static int corner_inset(int r, int j) {
    int dy2 = 2 * (r - j) - 1;
    for (int in = 0; in < r; in++) {
        int dx2 = 2 * (r - in) - 1;
        if (dx2 * dx2 + dy2 * dy2 <= 4 * r * r) return in;
    }
    return r;
}

static void fill_round(int x, int y, int w, int h, int r, uint32_t c, int top, int bottom) {
    for (int j = 0; j < h; j++) {
        int in = 0;
        if (top && j < r)               in = corner_inset(r, j);
        else if (bottom && j >= h - r)  in = corner_inset(r, h - 1 - j);
        gfx_span_a(x + in, y + j, w - 2 * in, c, 256);
    }
}

/* ---------------------------------------------------------------- */
/*  Керування вікном у заголовку:                                     */
/*  стрілка > / < на самому ЛІВОМУ краю показує/ховає білі кнопки     */
/*  -  []  x  у ПРАВІЙ частині заголовка.                             */
/*  []  = віконний режим (floating <-> tiling).                       */
/* ---------------------------------------------------------------- */
#define CTL_SLOT    22          /* ширина зони кліку одного значка */
#define CTL_G       9           /* розмір самої фігури */
#define CTL_X0      6           /* відступ від краю заголовка */
enum { CTL_ARROW = 0, CTL_MIN, CTL_MAX, CTL_CLOSE, CTL_COUNT };
#define C_CTL_ARROW C_TITLETEXT
#define C_CTL_CLOSE 0xE0604F    /* червоний */
#define C_CTL_MIN   0xD4AF37    /* жовтий */
#define C_CTL_MAX   0xD4AF37    /* жовтий */

static int ctl_slot_x(const gui_window_t *w, int i) {
    if (i == CTL_ARROW) return w->x + BORDER + CTL_X0;
    return w->x + w->w - BORDER - CTL_X0 - (CTL_COUNT - i) * CTL_SLOT;
}
static int title_text_x(const gui_window_t *w) { return ctl_slot_x(w, CTL_ARROW) + CTL_SLOT + 4; }
/* праворуч текст заголовка закінчується перед кнопками (якщо розкриті) */
static int title_text_x1(const gui_window_t *w) {
    return w->ctl_open ? ctl_slot_x(w, CTL_MIN) - 4 : w->x + w->w - BORDER - 8;
}

/* Який значок під точкою (x,y): CTL_* або -1 */
static int ctl_hit(const gui_window_t *w, int x, int y) {
    if (y < w->y + BORDER || y >= w->y + BORDER + GUI_TITLE_H) return -1;
    int ax = ctl_slot_x(w, CTL_ARROW);
    if (x >= ax && x < ax + CTL_SLOT) return CTL_ARROW;
    if (!w->ctl_open) return -1;
    int rx = x - ctl_slot_x(w, CTL_MIN);
    if (rx < 0 || rx >= 3 * CTL_SLOT) return -1;
    return CTL_MIN + rx / CTL_SLOT;
}

/* Крапка завтовшки 2 піксели, обрізана по [bx, bx+g) — щоб діагоналі виходили рівними */
static void ctl_dot(int bx, int px, int py, uint32_t c) {
    int x0 = px < bx ? bx : px, x1 = px + 2 > bx + CTL_G ? bx + CTL_G : px + 2;
    if (x1 > x0) gfx_fill(x0, py, x1 - x0, 1, c);
}

static void ctl_glyph(int slot_x, int cy, int kind, int open, uint32_t c) {
    const int g = CTL_G;
    int x = slot_x + (CTL_SLOT - g) / 2, y = cy - g / 2;
    switch (kind) {
    case CTL_ARROW:                                   /* ">" закрито, "<" розкрито */
        for (int r = 0; r < g; r++) {
            int d = r <= g / 2 ? r : g - 1 - r;       /* 0..4..0 */
            ctl_dot(x, open ? x + 1 + (g / 2 - d) : x + 1 + d, y + r, c);
        }
        break;
    case CTL_CLOSE:                                   /* x */
        for (int i = 0; i < g; i++) {
            ctl_dot(x, x + i, y + i, c);
            ctl_dot(x, x + g - 2 - i, y + i, c);
        }
        break;
    case CTL_MIN:                                     /* - */
        gfx_fill(x, cy - 1, g, 2, c);
        break;
    case CTL_MAX:                                     /* [] */
        gfx_fill(x,         y,         g, 2, c);
        gfx_fill(x,         y + g - 2, g, 2, c);
        gfx_fill(x,         y,         2, g, c);
        gfx_fill(x + g - 2, y,         2, g, c);
        break;
    }
}

static void draw_controls(const gui_window_t *win) {
    int cy = win->y + BORDER + GUI_TITLE_H / 2;
    ctl_glyph(ctl_slot_x(win, CTL_ARROW), cy, CTL_ARROW, win->ctl_open, C_CTL_ARROW);
    if (!win->ctl_open) return;
    ctl_glyph(ctl_slot_x(win, CTL_MIN),   cy, CTL_MIN,   0, C_CTL_MIN);
    ctl_glyph(ctl_slot_x(win, CTL_MAX),   cy, CTL_MAX,   0, C_CTL_MAX);
    ctl_glyph(ctl_slot_x(win, CTL_CLOSE), cy, CTL_CLOSE, 0, C_CTL_CLOSE);
}

static void draw_window(const gui_window_t *win, int active) {
    int R  = (win->maximized && !win_tiled(win)) ? 0 : WIN_R;
    int Ri = R > BORDER ? R - BORDER : 0;

    fill_round(win->x, win->y, win->w, win->h, R, active ? C_BORDER : C_BORDER_OFF, 1, 1);

    fill_round(win->x + BORDER, win->y + BORDER, win->w - 2 * BORDER, GUI_TITLE_H,
               Ri, active ? C_TITLE_ON : C_TITLE_OFF, 1, 0);
    {
        rect_t saved = clip;
        int x0 = imax(win->x + BORDER, clip.x), y0 = imax(win->y + BORDER, clip.y);
        int x1 = imin(title_text_x1(win), clip.x + clip.w);
        int y1 = imin(win->y + BORDER + GUI_TITLE_H, clip.y + clip.h);
        if (x1 > x0 && y1 > y0) {
            clip.x = x0; clip.y = y0; clip.w = x1 - x0; clip.h = y1 - y0;
            gfx_text(title_text_x(win), win->y + BORDER + (GUI_TITLE_H - UI_FH) / 2, win->title, C_TITLETEXT);
        }
        clip = saved;
    }
    draw_controls(win);

    int cx = client_x(win), cy = client_y(win);
    int cw = win->w - 2 * BORDER, ch = win->h - 2 * BORDER - GUI_TITLE_H;
    fill_round(cx, cy, cw, ch, Ri, C_CLIENT, 0, 1);

    rect_t saved = clip;
    int x0 = imax(cx, clip.x), y0 = imax(cy, clip.y);
    int x1 = imin(cx + cw, clip.x + clip.w), y1 = imin(cy + ch, clip.y + clip.h);
    if (x1 > x0 && y1 > y0) {
        clip.x = x0; clip.y = y0; clip.w = x1 - x0; clip.h = y1 - y0;
        if (win->ops && win->ops->paint) win->ops->paint((gui_window_t *)win, cx, cy, cw, ch, win->ctx);
        for (int i = 0; i < win->nwidgets; i++) {
            const widget_t *b = &win->widgets[i];
            if (b->used == W_LABEL) gfx_text(cx + b->x, cy + b->y, b->text, b->color);
            else if (b->used == W_BUTTON) draw_button(win, b);
        }
        if (win->resizable && !win->maximized && !win_tiled(win)) draw_grip(win);
    }
    clip = saved;
}

static int count_windows(void) {
    int n = 0;
    for (int i = 0; i < GUI_MAX_WINDOWS; i++) if (pool[i].used) n++;
    return n;
}

int gui_window_count(void) { return count_windows(); }

int gui_window_info(int slot, gui_win_info_t *out) {
    if (slot < 0 || slot >= GUI_MAX_WINDOWS || !out || !pool[slot].used) return 0;
    out->id        = slot;
    out->title     = pool[slot].title ? pool[slot].title : "";
    out->ws        = pool[slot].ws + 1;
    out->minimized = pool[slot].minimized;
    out->floating  = pool[slot].floating;
    out->focused   = (active_window() == &pool[slot]);
    return 1;
}

static void draw_tbutton(int x, int y, int w, int h, const char *text, int pressed, uint32_t color) {
    gfx_fill(x, y, w, h, C_BTN_FACE);
    if (pressed) gfx_bevel(x, y, w, h, C_BTN_DARK, C_BTN_LIGHT);
    else         gfx_bevel(x, y, w, h, C_BTN_LIGHT, C_BTN_DARK);
    int n = gui_strlen(text);
    int maxc = (w - 8) / 8;
    char buf[40];
    if (n > maxc) n = maxc;
    if (n > 38) n = 38;
    for (int i = 0; i < n; i++) buf[i] = text[i];
    buf[n] = 0;
    gfx_text(x + (w - UI_FW * n) / 2 + pressed, y + (h - UI_FH) / 2 + pressed, buf, color);
}

static int start_scale(void)
{
    /* бажаний масштаб — START_ICON_SCALE; зменшуємо лише якщо не влазить у таскбар */
    int s = START_ICON_SCALE;
    while (s > 1 && (taskbar_vertical() ? START_ICON_W : START_ICON_H) * s > (taskbar_vertical() ? GUI_TASKBAR_W : GUI_TASKBAR_H) - 2 * TB_PAD) s--;
    return s;
}

static int start_btn_w(void)
{
    return taskbar_vertical() ? GUI_TASKBAR_W - 2 * TB_PAD
                              : START_ICON_W * start_scale() + 16;
}

static int start_btn_h(void)
{
    return taskbar_vertical() ? GUI_TASKBAR_W - 2 * TB_PAD
                              : GUI_TASKBAR_H - 2 * TB_PAD;
}

static int start_btn_x(void)
{
    return taskbar_vertical() ? taskbar_x() + TB_PAD : START_X;
}

static int start_btn_y(void)
{
    return taskbar_vertical() ? taskbar_y() + TB_PAD : taskbar_y() + TB_PAD;
}

static int task_x0(void)
{
    return START_X + start_btn_w() + 8;
}

/* Працює і для горизонтальної, і для вертикальної панелі: масштаб підбирається під кнопку,
 * центрується за реальними розмірами малюнка (рядки start_icon коротші за START_ICON_W). */
static void draw_start_icon(int bx, int by, int bw, int bh)
{
    int s = START_ICON_SCALE;
    while (s > 1 && (START_ICON_CW * s > bw || START_ICON_CH * s > bh)) s--;

    int x0 = bx + (bw - START_ICON_CW * s) / 2;
    int y0 = by + (bh - START_ICON_CH * s) / 2;

    for (int iy = 0; iy < START_ICON_H; iy++)
        for (int ix = 0; ix < START_ICON_W; ix++) {
            char c = start_icon[iy][ix];
            if (c == ' ' || c == '\0') continue;
            gfx_fill(x0 + ix * s, y0 + iy * s, s, s, start_icon_color(c));
        }
}

static int task_btn_w(int count)
{
    if (count <= 0)
        return TASK_W;

    int w = 50;

    if (w < 40)
        w = 40;

    return w;
}

static const uint8_t rinset[4] = { 3, 2, 1, 1 };

static void gfx_span_a(int x, int y, int w, uint32_t c, int a) {
    if (y < clip.y || y >= clip.y + clip.h) return;
    int x0 = imax(x, clip.x), x1 = imin(x + w, clip.x + clip.w);
    if (x1 <= x0) return;
    uint32_t *p = &back[y * W + x0];
    int n = x1 - x0;
    if (a >= 256) { fill_row(p, c, n); return; }
    uint32_t cr = (c >> 16) & 255, cg = (c >> 8) & 255, cb = c & 255;
    uint32_t ua = (uint32_t)a, ia = (uint32_t)(256 - a);
    for (int i = 0; i < n; i++) {
        uint32_t q = p[i];
        uint32_t r = (cr * ua + ((q >> 16) & 255) * ia) >> 8;
        uint32_t g = (cg * ua + ((q >> 8) & 255) * ia) >> 8;
        uint32_t b = (cb * ua + (q & 255) * ia) >> 8;
        p[i] = (r << 16) | (g << 8) | b;
    }
}

static void gfx_rfill_a(int x, int y, int w, int h, uint32_t c, int a) {
    for (int j = 0; j < h; j++) {
        int in = 0;
        if (w >= 8 && h >= 8) {
            if (j < 4)           in = rinset[j];
            else if (j >= h - 4) in = rinset[h - 1 - j];
        }
        gfx_span_a(x + in, y + j, w - 2 * in, c, a);
    }
}

void gui_draw_rrect(int x, int y, int w, int h, uint32_t color) { gfx_rfill_a(x, y, w, h, color, 256); }

void gui_draw_char_scaled(int x, int y, char ch, uint32_t color, int s) {
    const uint8_t *g = font8x18[(uint8_t)ch];
    for (int row = 0; row < 18; row++) {
        uint8_t bits = g[row];
        int col = 0;
        while (col < 8) {
            if (!(bits & (0x80 >> col))) { col++; continue; }
            int run = 0;
            while (col + run < 8 && (bits & (0x80 >> (col + run)))) run++;
            gfx_fill(x + col * s, y + row * s, run * s, s, color);
            col += run;
        }
    }
}

/* Індекси: 0 APP, 1 TERMINAL, 2 EDITOR, 3 CALC, 4 POWER, 5 PAINT, 6 FILES, 7 BROWSER, 8 SETTINGS (додаткові).
 * Якщо в gui.h порядок GUI_ICON_* інший — переставте рядки в цих двох таблицях. */
#define ICON_BROWSER_ID  7
#define ICON_SETTINGS_ID 8
static const uint32_t *const menu_icon32[9] = {
    icon_app, icon_terminal, icon_editor, icon_calc, icon_power, icon_paint, icon_folder, icon_browser, icon_settings
};
static const uint32_t *const menu_icon16[9] = {
    icon_app_16, icon_terminal_16, icon_editor_16, icon_calc_16, icon_power_16, icon_paint_16, icon_folder_16, icon_browser_16, icon_settings_16
};

/* s==1 -> 16x16 (окремий рендер), s==2 -> 32x32 один до одного, більше — збільшення */
static void draw_menu_icon(int id, int x, int y, int s) {
    if (id < 0 || id > 8) id = 0;
    if (s <= 1) gui_draw_image(x, y, 16, 16, menu_icon16[id], 16, 16);
    else        gui_draw_image(x, y, 16 * s, 16 * s, menu_icon32[id], 32, 32);
}

/* У gui.h немає окремих іконок для браузера й налаштувань: якщо пункт/вікно має загальну іконку APP
 * і назва починається з "Browser" / "Settings" — беремо глобус / шестерню. */
static int label_starts(const char *label, const char *key) {
    for (int i = 0; key[i]; i++) {
        char c = label[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        if (c != key[i]) return 0;
    }
    return 1;
}
static int resolve_icon(int icon, const char *label) {
    if (icon == GUI_ICON_APP && label) {
        if (label_starts(label, "browser"))  return ICON_BROWSER_ID;
        if (label_starts(label, "settings")) return ICON_SETTINGS_ID;
    }
    return icon;
}

static void draw_task_icon(int x, int y, int icon_id, int scale)
{
    draw_menu_icon(icon_id, x, y, scale);
}

#define MENU_PW        (26 * UI_FW + 24)
#define MENU_SIDE_W    56
#define MENU_LX        (MENU_SIDE_W + MENU_PAD)
#define MENU_PAD       10
#define MENU_SEARCH_H  (UI_FH + 12)
#define MENU_ROW_H     (MENU_CARD_H + 6)
#define MENU_CARD_H    (UI_FH + 18)
#define MENU_ROWS      8
#define MENU_SB_W      8
#define MENU_CARD_W    (MENU_PW - MENU_PAD - MENU_SB_W - 2 * MENU_PAD)

#define MC_PANEL   (g_menu_pal.panel)
#define MC_BORDER  (g_menu_pal.border)
#define MC_SEARCH  (g_menu_pal.search)
#define MC_CARD    (g_menu_pal.card)
#define MC_CARD_ON (g_menu_pal.card_on)
#define MC_TEXT    (g_menu_pal.text)
#define MC_DIM     (g_menu_pal.dim)
#define MC_THUMB   (g_menu_pal.thumb)

typedef struct { const char *label; int icon; void (*fn)(void); } menu_item_t;
#define PW_N     4
#define PW_ROW_H (UI_FH + 14)
#define PW_W     (16 * UI_FW + 8)
#define PW_PAD   8
#define PW_BTN   36
enum { PW_SHUTDOWN = 0, PW_EXIT, PW_RESTART, PW_SLEEP };
static const char *const pw_labels[PW_N] = { "Shut down", "Exit GUI", "Restart", "Sleep" };
static int pw_open;
static int pw_sel;
static int sleeping;
static int sleep_moved;

static menu_item_t menu_items[GUI_MENU_MAX];
static int  menu_count;
static char menu_q[24];
static int  menu_qlen;
static int  menu_vis[GUI_MENU_MAX];
static int  menu_nvis;
static int  menu_sel = -1;
static int  menu_scroll;

int gui_menu_add_ex(const char *label, int icon, void (*fn)(void)) {
    if (menu_count >= GUI_MENU_MAX) return -1;
    menu_items[menu_count].label = label;
    menu_items[menu_count].icon = icon;
    menu_items[menu_count].fn = fn;
    return menu_count++;
}

int gui_menu_add(const char *label, void (*fn)(void)) { return gui_menu_add_ex(label, GUI_ICON_APP, fn); }

static char lc(char c) { return (char)cs_lower((unsigned char)c); }

static int menu_match(const char *label) {
    if (!menu_qlen) return 1;
    for (int i = 0; label[i]; i++) {
        int j = 0;
        while (j < menu_qlen && label[i + j] && lc(label[i + j]) == lc(menu_q[j])) j++;
        if (j == menu_qlen) return 1;
    }
    return 0;
}

static void menu_refilter(void) {
    menu_nvis = 0;
    for (int i = 0; i < menu_count; i++)
        if (menu_match(menu_items[i].label)) menu_vis[menu_nvis++] = i;
    menu_scroll = 0;
    menu_sel = menu_nvis ? 0 : -1;
}

static int menu_rows(void) {
    /* Для вертикальної панелі меню може використовувати майже всю висоту екрана. */
    int available_h = taskbar_vertical() ? H - 8 : H - GUI_TASKBAR_H - 4;
    int fit = (available_h - (3 * MENU_PAD + MENU_SEARCH_H) +
               (MENU_ROW_H - MENU_CARD_H)) / MENU_ROW_H;
    int r = MENU_ROWS < fit ? MENU_ROWS : fit;
    return r < 1 ? 1 : r;
}

static int menu_list_h(void) { return menu_rows() * MENU_ROW_H - (MENU_ROW_H - MENU_CARD_H); }

static void menu_rect(int *x, int *y, int *w, int *h) {
    int ph = MENU_PAD + MENU_SEARCH_H + MENU_PAD + menu_list_h() + MENU_PAD;

    *x = taskbar_position == GUI_TASKBAR_POS_RIGHT
       ? W - GUI_TASKBAR_W - (MENU_SIDE_W + MENU_PW) - 4
       : taskbar_position == GUI_TASKBAR_POS_LEFT
       ? GUI_TASKBAR_W + 4 : START_X;

    if (taskbar_position == GUI_TASKBAR_POS_TOP) {
        *y = GUI_TASKBAR_H + 4;
    } else if (taskbar_position == GUI_TASKBAR_POS_BOTTOM) {
        *y = H - GUI_TASKBAR_H - 4 - ph;
    } else {
        /* Вертикальне меню відкривається поруч із кнопкою Пуск, а не біля низу екрана. */
        *y = start_btn_y();
        if (*y + ph > H - 4) *y = H - 4 - ph;
        if (*y < 4) *y = 4;
    }

    *w = MENU_SIDE_W + MENU_PW;
    *h = ph;
}

static void inv_menu(void) {
    int x, y, w, h;
    menu_rect(&x, &y, &w, &h);
    gui_invalidate_rect(x, y, w, h);
}

static int menu_item_at(int px, int py) {
    int x, y, w, h;
    menu_rect(&x, &y, &w, &h);
    int lx = x + MENU_LX, ly = y + MENU_PAD + MENU_SEARCH_H + MENU_PAD;
    if (px < lx || px >= lx + MENU_CARD_W) return -1;
    int rel = py - ly;
    if (rel < 0) return -1;
    int row = rel / MENU_ROW_H;
    if (rel % MENU_ROW_H >= MENU_CARD_H || row >= menu_rows()) return -1;
    int v = menu_scroll + row;
    return v < menu_nvis ? v : -1;
}

static void menu_fit(void) {
    int rows = menu_rows();
    if (menu_sel < menu_scroll) menu_scroll = menu_sel;
    if (menu_sel >= menu_scroll + rows) menu_scroll = menu_sel - rows + 1;
}

static void menu_close(void) {
    if (!start_open) return;
    inv_menu();
    start_open = 0;
    pw_open = 0;
    inv_taskbar();
}

static void menu_open(void) {
    if (!menu_count) { if (launcher) launcher(); return; }
    start_open = 1;
    pw_open = 0;
    menu_qlen = 0;
    menu_refilter();
    inv_menu();
    inv_taskbar();
}

static void menu_toggle(void) { if (start_open) menu_close(); else menu_open(); }

static void menu_launch(int v) {
    if (v < 0 || v >= menu_nvis) return;
    void (*fn)(void) = menu_items[menu_vis[v]].fn;
    menu_close();
    if (fn) fn();
}

static void pw_btn_rect(int *x, int *y) {
    int mx, my, mw, mh;
    menu_rect(&mx, &my, &mw, &mh);
    *x = mx + 6 + (MENU_SIDE_W - 12 - PW_BTN) / 2;
    *y = my + 10;
}

static void pw_rect(int *x, int *y, int *w, int *h) {
    int bx, by;
    pw_btn_rect(&bx, &by);
    *x = bx + PW_BTN + 6;
    *y = by;
    *w = PW_W;
    *h = PW_N * PW_ROW_H + 2 * PW_PAD;
}

static int pw_item_at(int px, int py) {
    int x, y, w, h;
    pw_rect(&x, &y, &w, &h);
    if (px < x + 6 || px >= x + w - 6) return -1;
    int rel = py - (y + PW_PAD);
    if (rel < 0) return -1;
    int i = rel / PW_ROW_H;
    if (i >= PW_N || rel % PW_ROW_H >= PW_ROW_H - 4) return -1;
    return i;
}

static int pw_icon_px(int kind, int x, int y) {
    int dx = 2 * x - 15, dy = 2 * y - 15;
    if (kind == PW_EXIT) {
        if (x == 2 && y >= 2 && y <= 13) return 1;
        if ((y == 2 || y == 13) && x >= 2 && x <= 8) return 1;
        if ((y == 7 || y == 8) && x >= 6 && x <= 13) return 1;
        for (int j = 0; j < 4; j++)
            if (x == 10 + j && y >= 4 + j && y <= 11 - j) return 1;
        return 0;
    }
    if (kind == PW_RESTART) {
        int r2 = dx * dx + dy * dy;
        if (r2 >= 81 && r2 <= 196 && !(dx > 0 && dy < 0)) return 1;
        if (y == 3 && x == 13) return 1;
        if (y == 4 && x >= 12 && x <= 14) return 1;
        if (y == 5 && x >= 11 && x <= 15) return 1;
        if ((y == 6 || y == 7) && x >= 12 && x <= 14) return 1;
        return 0;
    }
    if (kind == PW_SLEEP) {
        int bx = dx - 7, by = dy + 5;
        return (dx * dx + dy * dy <= 169) && !(bx * bx + by * by <= 121);
    }
    return 0;
}

static void draw_pw_icon(int kind, int x, int y) {
    if (kind == PW_SHUTDOWN) { draw_menu_icon(GUI_ICON_POWER, x, y, 1); return; }
    for (int iy = 0; iy < 16; iy++)
        for (int ix = 0; ix < 16; ix++)
            if (pw_icon_px(kind, ix, iy)) gfx_fill(x + ix, y + iy, 1, 1, 0xF0F0F0);
}
static void gfx_text_up(int x, int bottom, const char *s, uint32_t fg, int sc) {
    for (int i = 0; s[i]; i++) {
        const uint8_t *g = font8x18[(uint8_t)s[i]];
        int top = bottom - (i + 1) * 8 * sc;
        for (int row = 0; row < 18; row++) {
            uint8_t bits = g[row];
            for (int col = 0; col < 8; col++)
                if (bits & (0x80 >> col))
                    gfx_fill(x + row * sc, top + (7 - col) * sc, sc, sc, fg);
        }
    }
}

static void draw_menu_side(int x, int y, int w, int h) {
    (void)w;
    int sw = MENU_SIDE_W - 12;
    gfx_rfill_a(x + 6, y + 6, sw, h - 12, MC_SEARCH, 256);

    int bx, by;
    pw_btn_rect(&bx, &by);
    gfx_rfill_a(bx, by, PW_BTN, PW_BTN, pw_open ? MC_CARD_ON : MC_CARD, 256);
    draw_menu_icon(GUI_ICON_POWER, bx + (PW_BTN - 32) / 2, by + (PW_BTN - 32) / 2, 2);

    const int sc = 2, len = 8;
    int text_h = len * 8 * sc;
    int bottom = y + h - 6 - 12;
    if (bottom - text_h > by + PW_BTN + 8)
        gfx_text_up(x + 6 + (sw - 18 * sc) / 2, bottom, "MerdenOS", C_BORDER, sc);
}

static void draw_power_popup(void) {
    if (!pw_open) return;
    int x, y, w, h;
    pw_rect(&x, &y, &w, &h);
    gfx_rfill_a(x, y, w, h, MC_PANEL, 256);
    gfx_fill(x + 3, y, w - 6, 1, MC_BORDER);
    gfx_fill(x + 3, y + h - 1, w - 6, 1, MC_BORDER);
    gfx_fill(x, y + 3, 1, h - 6, MC_BORDER);
    gfx_fill(x + w - 1, y + 3, 1, h - 6, MC_BORDER);

    for (int i = 0; i < PW_N; i++) {
        int ry = y + PW_PAD + i * PW_ROW_H, rh = PW_ROW_H - 4;
        int on = (i == pw_sel);
        gfx_rfill_a(x + 6, ry, w - 12, rh, on ? MC_CARD_ON : MC_CARD, 256);
        draw_pw_icon(i, x + 6 + 10, ry + (rh - 16) / 2);
        gfx_text(x + 6 + 10 + 16 + 10, ry + (rh - UI_FH) / 2, pw_labels[i], on ? 0xFFFFFF : MC_TEXT);
    }
}

static void power_screen(const char *msg) {
    mouse_cursor_hide();
    rect_t full = { 0, 0, W, H };
    clip = full;
    gfx_fill(0, 0, W, H, 0x000000);
    if (msg) gfx_text((W - gui_strlen(msg) * UI_FW) / 2, (H - UI_FH) / 2, msg, 0xC8C8C8);
    flip(full);
}

static void power_prepare(void) {
    asm volatile("cli");
    xhci_shutdown();
}

static void sleep_enter(void) {
    nrr = nfr = 0;
    power_screen(0);
    sleeping = 1;
    sleep_moved = 0;
}

static void sleep_poll(void) {
    gui_key_t k;
    int wake = 0;

    for (int n = 0; n < 64; n++) {
        int r = kbd_poll(&k);
        if (r < 0) break;
        if (r > 0) wake = 1;
    }

    if (mouse_poll()) {
        const mouse_state_t *m = mouse_get();
        sleep_moved += iabs(m->dx) + iabs(m->dy);
        if (m->pressed || m->wheel || sleep_moved >= 24) wake = 1;
    }

    if (!wake) {
        asm volatile("pause");
        return;
    }

    sleeping = 0;
    fm_x = fm_y = -1;
    mouse_cursor_show();
    gui_invalidate_all();
    flush();
}

static void pw_do(int i) {
    menu_close();
    switch (i) {
    case PW_EXIT:     quit_flag = 1; break;
    case PW_SLEEP:    sleep_enter(); break;
    case PW_SHUTDOWN: power_screen("Shutting down..."); power_prepare(); acpi_shutdown(); break;
    case PW_RESTART:  power_screen("Restarting...");    power_prepare(); acpi_reboot();   break;
    }
}

static void menu_key(const gui_key_t *k) {
    int c = k->code;
    if (c == GUI_KEY_ESC) {
        if (pw_open) { pw_open = 0; inv_menu(); }
        else menu_close();
        return;
    }
    if (c == GUI_KEY_TAB) {
        pw_open = !pw_open;
        pw_sel = 0;
        inv_menu();
        return;
    }
    if (pw_open) {
        if (c == GUI_KEY_ENTER) { pw_do(pw_sel); return; }
        if (c == GUI_KEY_UP || c == GUI_KEY_DOWN) {
            pw_sel = (pw_sel + (c == GUI_KEY_DOWN ? 1 : PW_N - 1)) % PW_N;
            inv_menu();
        }
        return;
    }
    if (c == GUI_KEY_ENTER) { menu_launch(menu_sel); return; }
    if (c == GUI_KEY_UP || c == GUI_KEY_DOWN) {
        if (!menu_nvis) return;
        int n = menu_sel + (c == GUI_KEY_DOWN ? 1 : -1);
        if (n < 0) n = menu_nvis - 1;
        if (n >= menu_nvis) n = 0;
        menu_sel = n;
        menu_fit();
        inv_menu();
        return;
    }
    if (c == GUI_KEY_BACKSPACE) {
        if (menu_qlen) { menu_qlen--; menu_refilter(); inv_menu(); }
        return;
    }
    if (c < 256 && cs_printable(c) && menu_qlen < (int)sizeof(menu_q)) {
        menu_q[menu_qlen++] = (char)c;
        menu_refilter();
        inv_menu();
    }
}

static int menu_wheel_at(int px, int py, int delta) {
    if (!start_open) return 0;
    int x, y, w, h;
    menu_rect(&x, &y, &w, &h);
    if (!in_rect(px, py, x, y, w, h)) return 0;
    int rows = menu_rows();
    if (menu_nvis > rows) {
        int ns = menu_scroll - delta;
        if (ns < 0) ns = 0;
        if (ns > menu_nvis - rows) ns = menu_nvis - rows;
        if (ns != menu_scroll) { menu_scroll = ns; inv_menu(); }
    }
    return 1;
}

static void draw_menu(void) {
    if (!start_open || !menu_count) return;
    int x, y, w, h;
    menu_rect(&x, &y, &w, &h);

    gfx_rfill_a(x, y, w, h, MC_PANEL, 236);
    gfx_fill(x + 3, y, w - 6, 1, MC_BORDER);
    gfx_fill(x + 3, y + h - 1, w - 6, 1, MC_BORDER);
    gfx_fill(x, y + 3, 1, h - 6, MC_BORDER);
    gfx_fill(x + w - 1, y + 3, 1, h - 6, MC_BORDER);

    draw_menu_side(x, y, w, h);

    int sx = x + MENU_LX, sy = y + MENU_PAD, sw = w - MENU_LX - MENU_PAD;
    int ty = sy + (MENU_SEARCH_H - UI_FH) / 2;
    gfx_rfill_a(sx, sy, sw, MENU_SEARCH_H, MC_SEARCH, 256);
    if (menu_qlen) {
        char buf[sizeof(menu_q) + 1];
        for (int i = 0; i < menu_qlen; i++) buf[i] = menu_q[i];
        buf[menu_qlen] = 0;
        gfx_text(sx + 10, ty, buf, MC_TEXT);
        gfx_fill(sx + 10 + UI_FW * menu_qlen, ty, 2, UI_FH, MC_TEXT);
    } else {
        gfx_fill(sx + 10, ty, 2, UI_FH, MC_TEXT);
        gfx_text(sx + 20, ty, "Search", MC_DIM);
    }

    int ly = y + MENU_PAD + MENU_SEARCH_H + MENU_PAD, rows = menu_rows();
    for (int r = 0; r < rows; r++) {
        int v = menu_scroll + r;
        if (v >= menu_nvis) break;
        const menu_item_t *it = &menu_items[menu_vis[v]];
        int cx = x + MENU_LX, cy = ly + r * MENU_ROW_H;
        int on = (v == menu_sel);
        gfx_rfill_a(cx, cy, MENU_CARD_W, MENU_CARD_H, on ? MC_CARD_ON : MC_CARD, 256);
        draw_menu_icon(resolve_icon(it->icon, it->label), cx + 8, cy + (MENU_CARD_H - 32) / 2, 2);
        gfx_text(cx + 8 + 32 + 12, cy + (MENU_CARD_H - UI_FH) / 2, it->label, on ? 0xFFFFFF : MC_TEXT);
        gfx_char(cx + MENU_CARD_W - UI_FW - 10, cy + (MENU_CARD_H - UI_FH) / 2, '>', on ? 0xFFFFFF : MC_DIM);
    }
    if (!menu_nvis) gfx_text(x + MENU_LX + 12, ly + 12, "No results", MC_DIM);

    int lh = menu_list_h();
    int bx = x + w - MENU_PAD - MENU_SB_W;
    int th = lh, tyy = ly;
    gfx_rfill_a(bx, ly, MENU_SB_W, lh, MC_SEARCH, 256);
    if (menu_nvis > rows) {
        th = lh * rows / menu_nvis;
        if (th < 16) th = 16;
        tyy = ly + (lh - th) * menu_scroll / (menu_nvis - rows);
    }
    gfx_rfill_a(bx, tyy, MENU_SB_W, th, MC_THUMB, 256);

    draw_power_popup();
}

static int ws_x0(void) { return (W - GUI_WORKSPACES * WS_CELL_W) / 2; }

/* ================= Network indicator + manager (GNOME-style popup) ================= */
#define NET_PAD     8
#define NET_ROW_H   (UI_FH + 8)
#define NET_ROWS    15
#define NET_AP_ROWS 6
#define NET_COLS    40
static int  net_open, net_pass_mode, net_sel, net_pass_len, net_last_state = -1;
static char net_pass[64], net_msg[48];

static int net_state_code(void) {      /* 0 offline, 1 wired, 2..5 Wi-Fi signal level */
    if (wifi_state() == WIFI_CONNECTED) { int r = wifi_rssi(); return r > -55 ? 5 : r > -65 ? 4 : r > -75 ? 3 : 2; }
    return net_link_up() ? 1 : 0;
}
static void net_icon_rect(int *x, int *y, int *w, int *h) {
    if (taskbar_vertical()) { *x = taskbar_x() + (GUI_TASKBAR_W - NET_W) / 2; *y = H - 76; *w = NET_W; *h = 18; }
    else { *x = NET_X(); *y = taskbar_y() + (GUI_TASKBAR_H - FLAG_H) / 2; *w = NET_W; *h = FLAG_H; }
}
static void net_popup_rect(int *x, int *y, int *w, int *h) {
    *w = NET_COLS * UI_FW + 2 * NET_PAD;
    *h = NET_ROWS * NET_ROW_H + 2 * NET_PAD;
    if (*w > W - 8) *w = W - 8;
    if (taskbar_vertical()) {
        *x = taskbar_position == GUI_TASKBAR_POS_RIGHT ? W - GUI_TASKBAR_W - *w - 4 : GUI_TASKBAR_W + 4;
        *y = H - *h - 4;
    } else {
        *x = W - *w - 6;
        *y = taskbar_position == GUI_TASKBAR_POS_TOP ? GUI_TASKBAR_H + 4 : H - GUI_TASKBAR_H - 4 - *h;
    }
    if (*y < 4) *y = 4;
}
static void inv_net(void) { int x, y, w, h; net_popup_rect(&x, &y, &w, &h); gui_invalidate_rect(x, y, w, h); inv_taskbar(); }

static void net_bars(int x, int y, int lit) {      /* 4 small bars, lit = 0..4 */
    for (int i = 0; i < 4; i++) gfx_fill(x + i * 5, y + 12 - (4 + i * 3), 3, 4 + i * 3, i < lit ? MC_TEXT : C_TASKDIM);
}
static void draw_net_icon(void) {
    int x, y, w, h; net_icon_rect(&x, &y, &w, &h);
    int st = net_state_code(), lit = st == 0 ? 0 : st == 1 ? 4 : st - 1;
    int bx = x + (w - 18) / 2;
    for (int i = 0; i < 4; i++) {
        int bh = 4 + i * 4;
        gfx_fill(bx + i * 5, y + h - 3 - bh, 3, bh, i < lit ? C_TASKTEXT : C_TASKDIM);
    }
    if (st == 0) gfx_fill(bx, y + h - 2, 18, 2, 0xE63946);
}
static int net_cat(char *d, int cap, int n, const char *s) { while (*s && n < cap - 1) d[n++] = *s++; d[n] = 0; return n; }
static void net_row_text(int r, const char *s, uint32_t col, int xoff) {
    int x, y, w, h; net_popup_rect(&x, &y, &w, &h);
    gfx_text(x + NET_PAD + 4 + xoff, y + NET_PAD + r * NET_ROW_H + (NET_ROW_H - UI_FH) / 2, s, col);
}
static void net_row_card(int r, int on) {
    int x, y, w, h; net_popup_rect(&x, &y, &w, &h);
    gfx_rfill_a(x + 6, y + NET_PAD + r * NET_ROW_H, w - 12, NET_ROW_H - 3, on ? MC_CARD_ON : MC_CARD, 256);
}

static void draw_net_popup(void) {
    if (!net_open) return;
    int x, y, w, h; net_popup_rect(&x, &y, &w, &h);
    gfx_rfill_a(x, y, w, h, MC_PANEL, 256);
    gfx_fill(x + 3, y, w - 6, 1, MC_BORDER);
    gfx_fill(x + 3, y + h - 1, w - 6, 1, MC_BORDER);
    gfx_fill(x, y + 3, 1, h - 6, MC_BORDER);
    gfx_fill(x + w - 1, y + 3, 1, h - 6, MC_BORDER);
    char b[64], ip[20]; int n;
    net_row_text(0, "Network", MC_TEXT, 0);
    n = net_cat(b, 64, 0, "Wired: "); net_cat(b, 64, n, net_link_up() ? "connected" : "no link");
    net_row_text(1, b, MC_TEXT, 0);
    if (net_ready()) {
        n = net_cat(b, 64, 0, "  IP "); net_fmt_ip(ip, net_get_ip()); n = net_cat(b, 64, n, ip);
        n = net_cat(b, 64, n, "  gw "); net_fmt_ip(ip, net_get_gw()); net_cat(b, 64, n, ip);
        net_row_text(2, b, C_TASKDIM, 0);
    }
    if (wifi_present()) {
        n = net_cat(b, 64, 0, "Wi-Fi: "); net_cat(b, 64, n, wifi_adapter_name());
        net_row_text(3, b, MC_TEXT, 0);
        if (wifi_state() == WIFI_CONNECTED) { n = net_cat(b, 64, 0, "  connected to "); net_cat(b, 64, n, wifi_current_ssid()); }
        else net_cat(b, 64, 0, "  not connected");
        net_row_text(4, b, C_TASKDIM, 0);
        net_row_card(5, 0);
        net_row_text(5, "Scan for networks", MC_TEXT, 6);
        int cnt = wifi_ap_count();
        for (int i = 0; i < NET_AP_ROWS && i < cnt; i++) {
            const wifi_ap_t *ap = wifi_ap(i);
            int on = (i == net_sel), r = 6 + i;
            net_row_card(r, on);
            int lvl = ap->rssi > -55 ? 4 : ap->rssi > -65 ? 3 : ap->rssi > -75 ? 2 : 1;
            net_bars(x + 6 + 8, y + NET_PAD + r * NET_ROW_H + 4, lvl);
            n = net_cat(b, 64, 0, ap->ssid);
            if (n > 24) { b[24] = 0; n = 24; }
            while (n < 26) b[n++] = ' ';
            b[n] = 0;
            n = net_cat(b, 64, n, ap->sec == WIFI_SEC_OPEN ? "open" : ap->sec == WIFI_SEC_PSK ? "secured" : "unsupported");
            net_row_text(r, b, on ? 0xFFFFFF : MC_TEXT, 28);
        }
        if (net_pass_mode) {
            const wifi_ap_t *ap = wifi_ap(net_sel);
            n = net_cat(b, 64, 0, "Password for "); net_cat(b, 64, n, ap ? ap->ssid : "");
            net_row_text(12, b, MC_TEXT, 0);
            net_row_card(13, 1);
            for (int i = 0; i < net_pass_len && i < 40; i++) b[i] = '*';
            b[net_pass_len < 40 ? net_pass_len : 40] = 0;
            n = net_pass_len < 40 ? net_pass_len : 40; b[n] = '_'; b[n + 1] = 0;
            net_row_text(13, b, 0xFFFFFF, 6);
            if (!net_msg[0]) net_row_text(14, "Enter - connect   Esc - cancel", C_TASKDIM, 0);
        }
    } else if (wifi_hw_known()) {
        net_row_text(3, "Wi-Fi: no driver for this card yet", MC_TEXT, 0);
        n = net_cat(b, 64, 0, "  hardware id "); net_cat(b, 64, n, wifi_hw_id());
        net_row_text(4, b, C_TASKDIM, 0);
        net_row_text(5, "  Tell the developer this id", C_TASKDIM, 0);
    } else {
        net_row_text(3, "Wi-Fi: no adapter found", MC_TEXT, 0);
        net_row_text(4, "  (VM: use a real PC or wifi=demo)", C_TASKDIM, 0);
    }
    if (net_msg[0]) net_row_text(14, net_msg, 0xE6A23C, 0);
}

static void net_close(void) { if (!net_open) return; net_open = 0; net_pass_mode = 0; net_pass_len = 0; net_pass[0] = 0; net_msg[0] = 0; inv_net(); }
static void net_toggle(void) {
    if (net_open) { net_close(); return; }
    if (start_open) menu_close();
    net_open = 1; net_pass_mode = 0; net_msg[0] = 0; net_sel = 0;
    inv_net();
}
static void net_set_msg(const char *s) { int n = 0; while (s[n] && n < 47) { net_msg[n] = s[n]; n++; } net_msg[n] = 0; }
static void net_do_connect(void) {
    int r = wifi_connect(net_sel, net_pass_len ? net_pass : 0);
    net_set_msg(r == 0 ? "Connected" : r == -2 ? "Passphrase must be 8-63 characters" : r == -3 ? "This security type is not supported" : "Connection failed");
    if (r == 0 || r == -3 || r == -1) { net_pass_mode = 0; }
    for (int i = 0; i < 64; i++) net_pass[i] = 0;
    net_pass_len = 0;
}
static void net_activate(void) {
    const wifi_ap_t *ap = wifi_ap(net_sel);
    net_msg[0] = 0;
    if (!ap) return;
    if (ap->sec == WIFI_SEC_PSK) { net_pass_mode = 1; net_pass_len = 0; net_pass[0] = 0; }
    else net_do_connect();
}
static void net_do_scan(void) {
    int n = wifi_scan();
    net_sel = 0; net_pass_mode = 0;
    net_set_msg(n < 0 ? "Scan failed" : n == 0 ? "No networks found" : "Scan finished");
}
static int net_mouse(int px, int py) {
    int ix, iy, iw, ih; net_icon_rect(&ix, &iy, &iw, &ih);
    if (in_rect(px, py, ix, iy, iw, ih)) { net_toggle(); return 1; }
    if (!net_open) return 0;
    int x, y, w, h; net_popup_rect(&x, &y, &w, &h);
    if (!in_rect(px, py, x, y, w, h)) { net_close(); return 0; }
    int r = (py - y - NET_PAD) / NET_ROW_H;
    if (wifi_present()) {
        if (r == 5) net_do_scan();
        else if (r >= 6 && r < 6 + NET_AP_ROWS && r - 6 < wifi_ap_count()) { net_sel = r - 6; net_activate(); }
    }
    inv_net();
    return 1;
}
static void net_key(const gui_key_t *k) {
    int c = k->code;
    if (c == GUI_KEY_ESC) { if (net_pass_mode) { net_pass_mode = 0; net_pass_len = 0; net_pass[0] = 0; net_msg[0] = 0; inv_net(); } else net_close(); return; }
    if (net_pass_mode) {
        if (c == GUI_KEY_ENTER) net_do_connect();
        else if (c == GUI_KEY_BACKSPACE) { if (net_pass_len > 0) net_pass[--net_pass_len] = 0; }
        else if (c >= 32 && c < 127 && net_pass_len < 63) { net_pass[net_pass_len++] = (char)c; net_pass[net_pass_len] = 0; }
    } else if (wifi_present()) {
        int cnt = wifi_ap_count(); if (cnt > NET_AP_ROWS) cnt = NET_AP_ROWS;
        if (c == GUI_KEY_DOWN && net_sel + 1 < cnt) net_sel++;
        else if (c == GUI_KEY_UP && net_sel > 0) net_sel--;
        else if (c == GUI_KEY_ENTER) net_activate();
        else if (c == 's' || c == 'S') net_do_scan();
    }
    inv_net();
}
static void net_poll(void) {            /* called with the clock tick: repaint the icon when the link state changes */
    int s = net_state_code();
    if (s != net_last_state) {
        net_last_state = s;
        int x, y, w, h; net_icon_rect(&x, &y, &w, &h);
        gui_invalidate_rect(x - 2, y - 2, w + 4, h + 4);
    }
}

static void draw_taskbar(void)
{
    int tx = taskbar_x(), ty = taskbar_y();
    int vertical = taskbar_vertical();
    gfx_fill(tx, ty, taskbar_w(), taskbar_h(), C_TASKBAR);

    if (vertical) {
        int edge = taskbar_position == GUI_TASKBAR_POS_LEFT ? tx + GUI_TASKBAR_W - 1 : tx;
        gfx_fill(edge, 0, 1, H, C_TASKLINE);

        int sbx = start_btn_x(), sby = start_btn_y();
        gfx_rfill_a(sbx + start_open, sby + start_open, start_btn_w(), start_btn_h(), C_TASKLINE, 256);
        draw_start_icon(sbx + start_open, sby + start_open, start_btn_w(), start_btn_h());

        int cy = sby + start_btn_h() + 8;
        for (int i = 0; i < GUI_WORKSPACES; i++) {
            int yy = cy + i * WS_CELL_W, has = 0;
            for (int j = 0; j < GUI_MAX_WINDOWS; j++)
                if (pool[j].used && pool[j].ws == i) { has = 1; break; }
            uint32_t tc = C_TASKTEXT;
            if (i == cur_ws) {
                /* Активний workspace виділяємо нейтральним тоном, без жовтої заливки. */
                gfx_rfill_a(tx + 8, yy + 2, GUI_TASKBAR_W - 16, WS_CELL_W - 4, C_TASKLINE, 256);
                tc = C_TASKTEXT;
            } else if (has) {
                gfx_rfill_a(tx + 8, yy + 2, GUI_TASKBAR_W - 16, WS_CELL_W - 4, C_TASKLINE, 256);
            } else tc = C_TASKDIM;
            gfx_char(tx + (GUI_TASKBAR_W - UI_FW) / 2, yy + (WS_CELL_W - UI_FH) / 2, (char)('1' + i), tc);
        }

        int iy = cy + GUI_WORKSPACES * WS_CELL_W + 8;
        int scale = 1;
        {
            int k = 0;
            for (int i = 0; i < GUI_MAX_WINDOWS; i++) {
                if (!pool[i].used || pool[i].ws != cur_ws) continue;
                int yy = iy + k * 36;
                if (yy + 32 > H - 80) break;
                gfx_rfill_a(tx + 8, yy, GUI_TASKBAR_W - 16, 32, C_TASKLINE, 256);
                draw_task_icon(tx + (GUI_TASKBAR_W - 16) / 2, yy + 8,
                               resolve_icon(pool[i].icon, pool[i].title), scale);
                k++;
            }
        }
        /* clock_txt має 5 символів (HH:MM), а не 2. Центруємо за реальною шириною. */
        gfx_text(tx + (GUI_TASKBAR_W - gui_strlen(clock_txt) * UI_FW) / 2,
                 H - 48, clock_txt, C_TASKTEXT);
        if (keyboard_layout == KBD_LAYOUT_UA) gfx_flag_ua(tx + 13, H - 25, 30, 20);
        else                                  gfx_flag_us(tx + 13, H - 25, 30, 20);
        draw_net_icon();
        return;
    }

    int by = ty + (GUI_TASKBAR_H - TB_BTN_H) / 2;
    int line_y = taskbar_position == GUI_TASKBAR_POS_TOP ? ty + GUI_TASKBAR_H - 1 : ty;
    gfx_fill(0, line_y, W, 1, C_TASKLINE);
    int sbw = start_btn_w(), sbh = start_btn_h(), sby = start_btn_y();
    draw_start_icon(start_btn_x() + start_open, sby + start_open, sbw, sbh);

    {
        int wx0 = ws_x0();
        int cy = ty + (GUI_TASKBAR_H - UI_FH) / 2;
        for (int i = 0; i < GUI_WORKSPACES; i++) {
            int x = wx0 + i * WS_CELL_W, has = 0;
            for (int j = 0; j < GUI_MAX_WINDOWS; j++)
                if (pool[j].used && pool[j].ws == i) { has = 1; break; }
            uint32_t tc = C_TASKTEXT;
            if (i == cur_ws) { gfx_rfill_a(x + 2, ty + 7, WS_CELL_W - 4, GUI_TASKBAR_H - 14, C_BORDER, 256); tc = C_ONACCENT; }
            else if (has) gfx_rfill_a(x + 2, ty + 7, WS_CELL_W - 4, GUI_TASKBAR_H - 14, C_TASKLINE, 256);
            else tc = C_TASKDIM;
            gfx_char(x + (WS_CELL_W - UI_FW) / 2, cy, (char)('1' + i), tc);
        }
    }
    int count = count_windows(), bw = task_btn_w(count), k = 0;
    for (int i = 0; i < GUI_MAX_WINDOWS; i++) {
        if (!pool[i].used || pool[i].ws != cur_ws) continue;
        int x = task_x0() + k * (bw + 4); k++;
        int scale = TB_BTN_H >= 32 ? 2 : 1;
        int iw = 16 * scale, ih = 16 * scale;
        draw_task_icon(x + (bw - iw) / 2, by + (TB_BTN_H - ih) / 2,
                       resolve_icon(pool[i].icon, pool[i].title), scale);
    }
    gfx_text(CLOCK_X(), ty + (GUI_TASKBAR_H - UI_FH) / 2, clock_txt, C_TASKTEXT);
    int flag_y = ty + (GUI_TASKBAR_H - FLAG_H) / 2;
    if (keyboard_layout == KBD_LAYOUT_UA) gfx_flag_ua(FLAG_X(), flag_y, FLAG_W, FLAG_H);
    else                                  gfx_flag_us(FLAG_X(), flag_y, FLAG_W, FLAG_H);
    draw_net_icon();
}

static int taskbar_click(int x, int y)
{
    if (!taskbar_contains(x, y)) return 0;
    if (in_rect(x, y, start_btn_x(), start_btn_y(), start_btn_w(), start_btn_h())) {
        menu_toggle();
        return 1;
    }
    if (taskbar_vertical()) {
        int first = start_btn_y() + start_btn_h() + 8;
        int rel = y - first;
        if (rel >= 0 && rel < GUI_WORKSPACES * WS_CELL_W) {
            gui_workspace_switch(rel / WS_CELL_W);
            return 1;
        }
        int iy = first + GUI_WORKSPACES * WS_CELL_W + 8;
        int k = (y - iy) / 36;
        if (y >= iy && k >= 0) {
            int n = 0;
            for (int i = 0; i < GUI_MAX_WINDOWS; i++) {
                if (!pool[i].used || pool[i].ws != cur_ws) continue;
                if (n++ != k) continue;
                gui_window_t *w = &pool[i], *act = active_window();
                if (w->minimized || w != act) gui_window_focus(w);
                else gui_window_minimize(w);
                return 1;
            }
        }
        return 1;
    }

    int ty = taskbar_y(), by = ty + (GUI_TASKBAR_H - TB_BTN_H) / 2;
    if (in_rect(x, y, ws_x0(), ty, GUI_WORKSPACES * WS_CELL_W, GUI_TASKBAR_H)) {
        gui_workspace_switch((x - ws_x0()) / WS_CELL_W);
        return 1;
    }
    int count = count_windows(), bw = task_btn_w(count), k = 0;
    gui_window_t *act = active_window();
    for (int i = 0; i < GUI_MAX_WINDOWS; i++) {
        if (!pool[i].used || pool[i].ws != cur_ws) continue;
        int bx = task_x0() + k * (bw + 4); k++;
        if (in_rect(x, y, bx, by, bw, TB_BTN_H)) {
            gui_window_t *w = &pool[i];
            if (w->minimized || w != act) gui_window_focus(w);
            else gui_window_minimize(w);
            return 1;
        }
    }
    return 1;
}
#define TR_BAND 64
static uint32_t trbuf[GUI_MAX_W * TR_BAND];

static void tb_ctx_invalidate(void)
{
    if (tb_ctx_open)
        gui_invalidate_rect(tb_ctx_x, tb_ctx_y, TB_CTX_W, TB_CTX_H);
}

static void tb_ctx_open_at(int x, int y)
{
    tb_ctx_x = x;
    tb_ctx_y = y;

    if (tb_ctx_x + TB_CTX_W > W)
        tb_ctx_x = W - TB_CTX_W;

    if (tb_ctx_y + TB_CTX_H > H)
        tb_ctx_y = H - TB_CTX_H;

    if (tb_ctx_x < 0) tb_ctx_x = 0;
    if (tb_ctx_y < 0) tb_ctx_y = 0;

    tb_ctx_open = 1;
    tb_ctx_invalidate();
}

static void tb_ctx_close(void)
{
    tb_ctx_invalidate();
    tb_ctx_open = 0;
}

#define TB_CTX_BG      0x241B12
#define TB_CTX_BORDER  0x70502D
#define TB_CTX_TEXT    0xE8D8B8
#define TB_CTX_LINE    0x49351F

static void draw_taskbar_context_menu(void)
{
    if (!tb_ctx_open)
        return;

    gfx_rfill_a(tb_ctx_x, tb_ctx_y,
                TB_CTX_W, TB_CTX_H, TB_CTX_BG, 256);

    gfx_fill(tb_ctx_x, tb_ctx_y,
             TB_CTX_W, 1, TB_CTX_BORDER);

    gfx_fill(tb_ctx_x, tb_ctx_y + TB_CTX_H - 1,
             TB_CTX_W, 1, TB_CTX_BORDER);

    gfx_fill(tb_ctx_x, tb_ctx_y,
             1, TB_CTX_H, TB_CTX_BORDER);

    gfx_fill(tb_ctx_x + TB_CTX_W - 1, tb_ctx_y,
             1, TB_CTX_H, TB_CTX_BORDER);

    gfx_text(tb_ctx_x + 12, tb_ctx_y + 7,
         "Top", TB_CTX_TEXT);

    gfx_text(tb_ctx_x + 12, tb_ctx_y + 37,
            "Bottom", TB_CTX_TEXT);

    gfx_text(tb_ctx_x + 12, tb_ctx_y + 67,
            "Left", TB_CTX_TEXT);

    gfx_text(tb_ctx_x + 12, tb_ctx_y + 97,
            "Right", TB_CTX_TEXT);
}

static int tb_ctx_click(int x, int y)
{
    if (!tb_ctx_open) return 0;

    if (in_rect(x, y, tb_ctx_x, tb_ctx_y,
                TB_CTX_W, TB_CTX_H))
    {
        int item = (y - tb_ctx_y) / TB_CTX_ROW;

        tb_ctx_close();

        if (item == 0)
            gui_taskbar_set_position(GUI_TASKBAR_POS_TOP);
        else if (item == 1)
            gui_taskbar_set_position(GUI_TASKBAR_POS_BOTTOM);
        else if (item == 2)
            gui_taskbar_set_position(GUI_TASKBAR_POS_LEFT);
        else if (item == 3)
            gui_taskbar_set_position(GUI_TASKBAR_POS_RIGHT);
        
        return 1;
    }

    tb_ctx_close();
    return 0;
}

static void taskbar_right_click(int x, int y)
{
    if (taskbar_contains(x, y))
        tb_ctx_open_at(x, y);
}

static void draw_window_alpha(const gui_window_t *win, int active, rect_t r) {
    rect_t saved = clip;
    int cx = client_x(win), cy = client_y(win);
    int cw = win->w - 2 * BORDER, ch = win->h - 2 * BORDER - GUI_TITLE_H;

    int x0 = imax(r.x, win->x), x1 = imin(r.x + r.w, win->x + win->w);
    int y0 = imax(r.y, win->y), y1 = imin(r.y + r.h, win->y + win->h);
    if (x1 <= x0 || y1 <= y0) return;

    uint32_t ua = (uint32_t)win->alpha + 1, ia = 256 - ua;
    int w = x1 - x0;

    for (int by = y0; by < y1; by += TR_BAND) {
        int bh = imin(TR_BAND, y1 - by);
        for (int j = 0; j < bh; j++)
            copy_row(&trbuf[j * w], &back[(by + j) * W + x0], w);

        clip.x = x0; clip.y = by; clip.w = w; clip.h = bh;
        draw_window(win, active);

        int bx0 = imax(x0, cx), bx1 = imin(x1, cx + cw);
        for (int j = 0; j < bh; j++) {
            int y = by + j;
            if (y < cy || y >= cy + ch) continue;
            for (int x = bx0; x < bx1; x++) {
                uint32_t *p = &back[y * W + x];
                uint32_t s = *p;
                if (s == C_BORDER || s == C_BORDER_OFF) continue;
                uint32_t b = trbuf[j * w + (x - x0)];
                uint32_t rr_ = (((s >> 16) & 255) * ua + ((b >> 16) & 255) * ia) >> 8;
                uint32_t gg_ = (((s >> 8) & 255) * ua + ((b >> 8) & 255) * ia) >> 8;
                uint32_t bb_ = ((s & 255) * ua + (b & 255) * ia) >> 8;
                *p = (rr_ << 16) | (gg_ << 8) | bb_;
            }
        }
    }
    clip = saved;
}

/* ---- виділення рамкою (rubber band) ---- */

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static rect_t sel_rect(void) {
    int x0 = imin(sel_ax, sel_bx), y0 = imin(sel_ay, sel_by);
    int x1 = imax(sel_ax, sel_bx), y1 = imax(sel_ay, sel_by);
    rect_t r = { x0, y0, x1 - x0 + 1, y1 - y0 + 1 };
    return r;
}

static void sel_edges_inv(rect_t r) {
    gui_invalidate_rect(r.x, r.y, r.w, 2);
    gui_invalidate_rect(r.x, r.y + r.h - 2, r.w, 2);
    gui_invalidate_rect(r.x, r.y, 2, r.h);
    gui_invalidate_rect(r.x + r.w - 2, r.y, 2, r.h);
}

static void sel_move(int mx, int my) {
    mx = clampi(mx, desk_x0(), desk_x1() - 1);
    my = clampi(my, desk_y0(), desk_y1() - 1);

    if (!sel_active) {
        if (iabs(mx - sel_ax) + iabs(my - sel_ay) < SEL_THRESHOLD) return;
        sel_active = 1;
        sel_bx = sel_ax; sel_by = sel_ay;
    }
    if (mx == sel_bx && my == sel_by) return;

    rect_t o = sel_rect();
    sel_bx = mx; sel_by = my;
    rect_t n = sel_rect();

    add_render_minus(o, n);      /* де було, а тепер нема */
    add_render_minus(n, o);      /* де з'явилось */
    sel_edges_inv(o);            /* рамки старого й нового */
    sel_edges_inv(n);
}

static void sel_end(void) {
    if (sel_active) {
        rect_t r = sel_rect();
        gui_invalidate_rect(r.x, r.y, r.w, r.h);
    }
    sel_active = sel_pending = 0;
}

static void sel_draw(void) {
    if (!sel_active) return;
    rect_t r = sel_rect();
    for (int j = 0; j < r.h; j++)
        gfx_span_a(r.x, r.y + j, r.w, SEL_FILL, SEL_ALPHA);
    gfx_fill(r.x, r.y, r.w, 1, SEL_EDGE);
    gfx_fill(r.x, r.y + r.h - 1, r.w, 1, SEL_EDGE);
    gfx_fill(r.x, r.y, 1, r.h, SEL_EDGE);
    gfx_fill(r.x + r.w - 1, r.y, 1, r.h, SEL_EDGE);
}

static void draw_scene(rect_t r) {
    clip = r;
#ifdef GUI_STATS
    stat_render_px += (unsigned long)r.w * (unsigned long)r.h;
#endif

    if (r.y < desk_y1() && r.y + r.h > desk_y0()) {
        if (have_wall) gfx_blit_wall();
        else           gfx_fill(desk_x0(), desk_y0(), desk_w(), desk_h(), C_DESKTOP);
    }

    gui_window_t *act = active_window();
    for (int i = 0; i < norder; i++) {
        gui_window_t *w = order[i];
        int off = 0;
        if (ws_anim) {
            if (w->minimized) continue;
            if (w->ws == cur_ws)       off = ws_dir * (W - ws_off);
            else if (w->ws == ws_from) off = -ws_dir * ws_off;
            else continue;
        } else if (!win_visible(w)) continue;

        w->x += off;
        rect_t wr = { w->x, w->y, w->w, w->h };
        if (rect_overlap(&wr, &r)) {
            if (w->alpha < 255) draw_window_alpha(w, w == act, r);
            else                draw_window(w, w == act);
        }
        w->x -= off;
        if (off) continue;

        if (w == drop_target) {
            const int t = 3;
            const uint32_t hc = 0xFFE27A;
            gfx_fill(w->x, w->y, w->w, t, hc);
            gfx_fill(w->x, w->y + w->h - t, w->w, t, hc);
            gfx_fill(w->x, w->y, t, w->h, hc);
            gfx_fill(w->x + w->w - t, w->y, t, w->h, hc);
        }
    }

    sel_draw();

    {
        rect_t tb = { taskbar_x(), taskbar_y(), taskbar_w(), taskbar_h() };
        if (rect_overlap(&tb, &r)) draw_taskbar();
    }
    draw_menu();
    draw_taskbar_context_menu();
    draw_net_popup();
}

static void flip(rect_t r) {
    uint32_t *fb = (uint32_t *)(uintptr_t)framebuffer_addr;
    uint32_t stride = framebuffer_pitch / 4;
#ifdef GUI_STATS
    stat_flip_px += (unsigned long)r.w * (unsigned long)r.h;
#endif
    for (int y = r.y; y < r.y + r.h; y++)
        copy_row(fb + stride * (uint32_t)y + (uint32_t)r.x, &back[y * W + r.x], r.w);
}

static int vsync_ok = 1;

static void wait_vblank(void) {
    if (intel_gpu_present() && intel_gpu_wait_vblank()) return;    /* real Intel laptop: hardware frame counter */
    if (!vsync_ok) return;
    uint8_t st = inb(0x3DA);
    if (st == 0xFF) { vsync_ok = 0; return; }          /* порту нема */
    if (st & 8) return;                                /* вже в гасінні */
    uint64_t dl = i2c_now() + 20ull * (uint64_t)i2c_cycles_per_ms();
    while (!(inb(0x3DA) & 8)) {
        if (i2c_now() > dl) { vsync_ok = 0; return; }  /* ніколи не гасне: не емулюється */
    }
}

static void flush(void) {
    if (sleeping) { nrr = nfr = 0; return; }
    if (!nrr && !nfr) return;

    rect_t out[2 * MAX_RECTS];
    int n = 0;

    for (int i = 0; i < nrr; i++) {
        rect_t q = rr[i];
        if (!rect_clip_screen(&q)) continue;
        draw_scene(q);
        out[n++] = q;
    }
    nrr = 0;
    for (int i = 0; i < nfr; i++) {
        rect_t q = fr[i];
        if (rect_clip_screen(&q)) out[n++] = q;
    }
    nfr = 0;

    /* копіюємо зверху вниз: курсор променя розгортки йде в тому ж напрямку, тож розриви менш помітні */
    for (int i = 1; i < n; i++) {
        rect_t t = out[i];
        int j = i - 1;
        while (j >= 0 && out[j].y > t.y) { out[j + 1] = out[j]; j--; }
        out[j + 1] = t;
    }

    int redraw = 0, cxp, cyp, cwp, chp;
    if (mouse_cursor_bounds(&cxp, &cyp, &cwp, &chp)) {
        rect_t c = { cxp, cyp, cwp, chp };
        for (int i = 0; i < n; i++) if (rect_overlap(&out[i], &c)) { redraw = 1; break; }
    }
    {
        /* Розриви картинки: ми пишемо прямо у видиму відеопам'ять, поки промінь розгортки її показує.
         * Для великих оновлень чекаємо початку вертикального гасіння (VGA status 0x3DA, біт 3) і копіюємо
         * зверху вниз — копіювання йде попереду променя. Якщо порту нема / біт не змінюється — самі себе
         * вимикаємо, щоб не гальмувати. */
        long px = 0;
        for (int i = 0; i < n; i++) px += (long)out[i].w * out[i].h;
        if (px >= 40000) wait_vblank();
    }
    for (int i = 0; i < n; i++) flip(out[i]);
    /* курсор не ховаємо (це давало мерехтіння), а малюємо поверх чистої сцени з backbuffer */
    if (redraw) mouse_cursor_redraw_from(back, W);
}

static void update_clock(void) {
    RTC_TIME t = rtc_get_time();
    char s[8];
    int h = t.hour % 100, m = t.minute % 100;
    s[0] = (char)('0' + h / 10); s[1] = (char)('0' + h % 10); s[2] = ':';
    s[3] = (char)('0' + m / 10); s[4] = (char)('0' + m % 10); s[5] = 0;
    int changed = 0;
    for (int i = 0; i < 6; i++) if (clock_txt[i] != s[i]) { clock_txt[i] = s[i]; changed = 1; }
    if (changed) {
        if (taskbar_vertical()) gui_invalidate_rect(taskbar_x(), H - 52, GUI_TASKBAR_W, 24);
        else gui_invalidate_rect(CLOCK_X() - 2, taskbar_y(), CLOCK_W + 8, GUI_TASKBAR_H);
    }
    net_poll();
}

int gui_init(void) {
    if (framebuffer_addr == 0 || framebuffer_bpp != 32) return 0;
    if (framebuffer_width > GUI_MAX_W || framebuffer_height > GUI_MAX_H) return 0;
    W = (int)framebuffer_width;
    H = (int)framebuffer_height;

    {
        uint32_t need = (uint32_t)W * (uint32_t)H;
        if (back && buf_px != need) { kfree(back); back = 0; kfree(wall); wall = 0; }
        if (!back) {
            back = (uint32_t *)kmalloc((size_t)need * 4u);
            if (!back) return 0;                       /* мало ОЗУ: GUI недоступний, шел працює */
            wall = (uint32_t *)kmalloc((size_t)need * 4u);   /* може не вийти — тоді суцільний фон без шпалер */
            buf_px = need;
        }
    }

    intel_gpu_init();   /* real hardware: vblank from the Intel display engine (VGA 0x3DA is not wired on UEFI laptops) */
#if GUI_FB_WRITE_COMBINING
    {
        int wc = framebuffer_enable_wc();      /* швидкий запис у відеопам'ять: менше лагів і розривів */
        uint32_t mbs = framebuffer_bench_mb_s();
        klog("gui: framebuffer write-combining %s, write speed ~%u MB/s", wc ? "ON" : "OFF", mbs);
    }
#endif

    for (int i = 0; i < GUI_MAX_WINDOWS; i++) pool[i].used = 0;
    norder = 0;
    ntiles = 0;
    drag_win = size_win = press_win = 0;
    drop_target = 0;
    cur_ws = 0;
    ws_anim = 0; ws_off = 0;
    fm_x = fm_y = -1;
    cap_win = 0;
    press_btn = 0;
    nrr = nfr = 0;
    have_wall = 0;
    quit_flag = 0;
    launcher = 0;
    start_open = 0;
    pw_open = 0;
    sleeping = 0;
    menu_count = 0;
    menu_nvis = 0;
    menu_qlen = 0;
    menu_sel = -1;
    menu_scroll = 0;
    k_shift = k_ctrl = k_alt = k_caps = k_e0 = 0;
    k_super = k_super_used = 0;
    sel_pending = sel_active = 0;
    ticks = 0;
    clock_txt[0] = 0;
    update_clock();
    mouse_cursor_set_backing(back, W);   /* курсор не читає відеопам'ять — "що під ним" беремо з backbuffer */
    gui_invalidate_all();
    return 1;
}

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* ---- шпалери з PNG (стисла альтернатива BMP): те саме кадрування, що й у gui_set_wallpaper_bmp ---- */

static struct { uint32_t oy, ch; int dy; } wpc;

static int wp_row(uint32_t y, const uint32_t *row, uint32_t w, void *user) {
    (void)w; (void)user;
    while (wpc.dy < H) {
        uint32_t sy = wpc.oy + (uint32_t)wpc.dy * wpc.ch / (uint32_t)H;
        if (sy > y) break;
        if (sy == y) {
            uint32_t *dst = &wall[wpc.dy * W];
            for (int x = 0; x < W; x++) {
                uint32_t p = row[xmap[x]];
                uint32_t a = p >> 24;
                uint32_t r = (p >> 16) & 0xFF, g = (p >> 8) & 0xFF, b = p & 0xFF;
                if (a != 255) { r = r * a / 255; g = g * a / 255; b = b * a / 255; }
                dst[x] = (r << 16) | (g << 8) | b;
            }
        }
        wpc.dy++;
    }
    return wpc.dy >= H;                 /* усі рядки екрана готові — далі декодувати не треба */
}

int gui_set_wallpaper_png(const uint8_t *d, uint32_t size) {
    wp_data = d; wp_size = size;
    have_wall = 0;
    if (!wall) return 0;
    png_info_t inf;
    if (W == 0 || !d || png_info(d, size, &inf) != PNG_OK) return 0;

    uint32_t sw = inf.width, sh = inf.height;
    uint32_t cw, ch;
    if ((uint64_t)sw * (uint32_t)H > (uint64_t)sh * (uint32_t)W) { ch = sh; cw = sh * (uint32_t)W / (uint32_t)H; }
    else                                                         { cw = sw; ch = sw * (uint32_t)H / (uint32_t)W; }
    if (cw == 0) cw = 1;
    if (ch == 0) ch = 1;
    uint32_t ox = (sw - cw) / 2, oy = (sh - ch) / 2;

    for (int x = 0; x < W; x++) xmap[x] = (int)(ox + (uint32_t)x * cw / (uint32_t)W);

    wpc.oy = oy; wpc.ch = ch; wpc.dy = 0;
    int rc = png_decode_rows(d, size, wp_row, 0);
    if (rc != PNG_OK && !(rc == PNG_E_ABORT && wpc.dy >= H)) return 0;

    have_wall = 1;
    gui_invalidate_all();
    return 1;
}

/* Сама визначає формат: PNG або BMP */
int gui_set_wallpaper(const uint8_t *d, uint32_t size) {
    if (d && size >= 8 && d[0] == 0x89 && d[1] == 'P' && d[2] == 'N' && d[3] == 'G')
        return gui_set_wallpaper_png(d, size);
    return gui_set_wallpaper_bmp(d, size);
}


int gui_set_wallpaper_bmp(const uint8_t *d, uint32_t size) {
    wp_data = d; wp_size = size;
    have_wall = 0;
    if (!wall) return 0;
    if (W == 0 || !d || size < 54 || d[0] != 'B' || d[1] != 'M') return 0;

    uint32_t off = rd32(d + 10);
    int32_t  bw  = (int32_t)rd32(d + 18);
    int32_t  bh  = (int32_t)rd32(d + 22);
    uint32_t bpp = (uint32_t)(d[28] | (d[29] << 8));
    uint32_t cmp = rd32(d + 30);
    if (bpp != 24 || cmp != 0 || bw <= 0 || bh == 0) return 0;

    int top_down = bh < 0;
    uint32_t sw = (uint32_t)bw, sh = (uint32_t)(top_down ? -bh : bh);
    if (sw > 16384 || sh > 16384) return 0;

    uint32_t row = (sw * 3 + 3) & ~3u;
    if (off >= size || (uint64_t)off + (uint64_t)row * sh > size) return 0;

    uint32_t cw, ch;
    if ((uint64_t)sw * (uint32_t)H > (uint64_t)sh * (uint32_t)W) { ch = sh; cw = sh * (uint32_t)W / (uint32_t)H; }
    else                                                         { cw = sw; ch = sw * (uint32_t)H / (uint32_t)W; }
    if (cw == 0) cw = 1;
    if (ch == 0) ch = 1;
    uint32_t ox = (sw - cw) / 2, oy = (sh - ch) / 2;

    for (int x = 0; x < W; x++) xmap[x] = (int)(ox + (uint32_t)x * cw / (uint32_t)W);

    for (int y = 0; y < H; y++) {
        uint32_t sy = oy + (uint32_t)y * ch / (uint32_t)H;
        const uint8_t *line = d + off + (uint32_t)(top_down ? sy : sh - 1 - sy) * row;
        uint32_t *dst = &wall[y * W];
        for (int x = 0; x < W; x++) {
            const uint8_t *px = line + xmap[x] * 3;
            dst[x] = ((uint32_t)px[2] << 16) | ((uint32_t)px[1] << 8) | px[0];
        }
    }
    have_wall = 1;
    gui_invalidate_all();
    return 1;
}

gui_window_t *gui_window_create(int x, int y, int w, int h, const char *title) {
    for (int i = 0; i < GUI_MAX_WINDOWS; i++) {
        if (pool[i].used) continue;
        gui_window_t *win = &pool[i];
        if (w < MIN_W) w = MIN_W;
        if (h < MIN_H) h = MIN_H;
        if (x < desk_x0()) x = desk_x0();
        if (x + w > desk_x1()) x = desk_x1() - w;
        if (y < desk_y0()) y = desk_y0();
        if (y + h > desk_y1()) y = desk_y1() - h;
        win->used = 1;
        win->x = x; win->y = y; win->w = w; win->h = h;
        win->fx = x; win->fy = y; win->fw = w; win->fh = h;
        win->floating = 0;
        win->alpha = 255;
        win->anim = 0; win->anim_new = 0; win->pend_rs = 0; win->dragging = 0;
        win->ws = cur_ws;
        win->title = title ? title : "";
        win->icon = GUI_ICON_APP;
        win->minimized = win->maximized = win->resizable = 0;
        win->ctl_open = 0;
        win->ops = 0; win->ctx = 0;
        win->nwidgets = 0;
        for (int k = 0; k < GUI_MAX_WIDGETS; k++) win->widgets[k].used = 0;

        gui_window_t *prev = active_window();
        if (prev) gui_window_invalidate(prev);
        order[norder++] = win;

        if (GUI_TILING) {
            for (int k = 0; k < norder; k++)
                if (order[k] != win && win_tiled(order[k])) order[k]->maximized = 0;
            tile_add(win);
            win->anim_new = 1;
            tile_layout();
            win->anim_new = 0;
        }

        gui_window_invalidate(win);
        inv_taskbar();
        return win;
    }
    return 0;
}

void gui_window_set_icon(gui_window_t *win, int icon)
{
    if (!win || !win->used)
        return;

    if (icon < 0 || icon >= 7)
        icon = GUI_ICON_APP;

    win->icon = icon;
    if (icon == GUI_ICON_TERMINAL && theme_term_alpha() < 255)
        gui_window_set_alpha(win, theme_term_alpha());
    inv_taskbar();
}

void gui_window_set_alpha(gui_window_t *win, int alpha)
{
    if (!win || !win->used) return;
    if (alpha < 0) alpha = 0;
    if (alpha > 255) alpha = 255;
    win->alpha = alpha;
    gui_window_invalidate(win);
}

/* Settings змінив % прозорості: оновити всі відкриті термінали */
void gui_apply_terminal_alpha(void)
{
    for (int i = 0; i < GUI_MAX_WINDOWS; i++)
        if (pool[i].used && pool[i].icon == GUI_ICON_TERMINAL)
            gui_window_set_alpha(&pool[i], theme_term_alpha());
}

void gui_window_close(gui_window_t *win) {
    if (!win || !win->used) return;
    gui_window_invalidate(win);
    reset_interaction(win);

    const gui_ops_t *ops = win->ops;
    void *ctx = win->ctx;

    int i = 0;
    while (i < norder && order[i] != win) i++;
    for (; i < norder - 1; i++) order[i] = order[i + 1];
    if (norder > 0) norder--;
    win->used = 0;
    win->anim = 0; win->pend_rs = 0;

    tile_remove(win);
    tile_layout_ws(win->ws);

    if (ops && ops->close) ops->close(win, ctx);

    gui_window_t *a = active_window();
    if (a) gui_window_invalidate(a);
    inv_taskbar();
}

void gui_window_request_close(gui_window_t *win) {
    if (!win || !win->used) return;
    if (win->ops && win->ops->can_close && !win->ops->can_close(win, win->ctx)) return;
    gui_window_close(win);
}

void gui_window_invalidate_title(gui_window_t *win) {
    if (!win || !win->used) return;
    gui_invalidate_rect(win->x, win->y, win->w, GUI_TITLE_H + 2 * BORDER);
    inv_taskbar();
}

static uint32_t tmprow[GUI_MAX_W];
static void move_block(rect_t s, int dx, int dy) {
    if (dy > 0) {
        for (int y = s.y + s.h - 1; y >= s.y; y--) {
            copy_row(tmprow, &back[y * W + s.x], s.w);
            copy_row(&back[(y + dy) * W + s.x + dx], tmprow, s.w);
        }
    } else {
        for (int y = s.y; y < s.y + s.h; y++) {
            copy_row(tmprow, &back[y * W + s.x], s.w);
            copy_row(&back[(y + dy) * W + s.x + dx], tmprow, s.w);
        }
    }
}

void gui_window_move(gui_window_t *win, int x, int y) {
    if (!win || !win->used || win->maximized) return;
    if (win_tiled(win)) return;
    int y0 = desk_y0(), y1 = desk_y1();
    int min_x = desk_x0() + 40 - win->w, max_x = desk_x1() - 40;
    int min_y = y0,          max_y = y1 - GUI_TITLE_H;
    if (x < min_x) x = min_x;
    if (x > max_x) x = max_x;
    if (y < min_y) y = min_y;
    if (y > max_y) y = max_y;
    if (x == win->x && y == win->y) return;

    int dx = x - win->x, dy = y - win->y;

    if (!win->minimized && win->alpha >= 255 && win == active_window() &&
        win->y >= y0 && y >= y0 &&
        win->y + win->h <= y1 && y + win->h <= y1) {
        flush();

        rect_t oldr = { win->x, win->y, win->w, win->h };
        rect_t newr = { x, y, win->w, win->h };
        rect_t os = oldr;
        rect_t ns = newr;
        rect_t ds = oldr;

        if (rect_clip_screen(&os) && rect_clip_screen(&ns)) {
            ds.x = os.x + dx; ds.y = os.y + dy; ds.w = os.w; ds.h = os.h;
            if (rect_clip_screen(&ds)) {
                rect_t src = { ds.x - dx, ds.y - dy, ds.w, ds.h };
                move_block(src, dx, dy);
                win->x = x; win->y = y;
                add_render_minus(os, newr);
                add_render_minus(ns, ds);
                list_add(fr, &nfr, ns);

                int r = WIN_R;
                gui_invalidate_rect(x,              y,              r, r);
                gui_invalidate_rect(x + win->w - r, y,              r, r);
                gui_invalidate_rect(x,              y + win->h - r, r, r);
                gui_invalidate_rect(x + win->w - r, y + win->h - r, r, r);
                return;
            }
        }
    }

    gui_window_invalidate(win);
    win->x = x; win->y = y;
    gui_window_invalidate(win);
}

static widget_t *add_widget(gui_window_t *win, int type) {
    if (!win || win->nwidgets >= GUI_MAX_WIDGETS) return 0;
    widget_t *b = &win->widgets[win->nwidgets++];
    b->used = (uint8_t)type;
    b->fn = 0; b->ctx = 0; b->color = 0;
    return b;
}

int gui_add_label(gui_window_t *win, int x, int y, const char *text, uint32_t color) {
    widget_t *b = add_widget(win, W_LABEL);
    if (!b) return -1;
    b->x = x; b->y = y; b->w = UI_FW * gui_strlen(text); b->h = UI_FH;
    b->text = text; b->color = color;
    gui_window_invalidate_client(win);
    return win->nwidgets - 1;
}

int gui_add_button(gui_window_t *win, int x, int y, int w, int h, const char *text,
                   gui_click_fn fn, void *ctx) {
    widget_t *b = add_widget(win, W_BUTTON);
    if (!b) return -1;
    b->x = x; b->y = y; b->w = w; b->h = h;
    b->text = text; b->fn = fn; b->ctx = ctx;
    gui_window_invalidate_client(win);
    return win->nwidgets - 1;
}

static int kbd_poll(gui_key_t *out) {
    uint8_t s = inb(0x64);
    if (!(s & 0x01)) return -1;
    if (s & 0x20) { ps2_mouse_feed(inb(0x60)); return 0; }
    uint8_t sc = inb(0x60);

    if (sc == 0xE0) { k_e0 = 1; return 0; }

    int rel = (sc & 0x80) != 0;
    sc &= 0x7F;
    int ext = k_e0;
    k_e0 = 0;

    if (ext && (sc == 0x5B || sc == 0x5C)) {
        if (!rel) {
            if (!k_super) { k_super = 1; k_super_used = 0; }
            return 0;
        }
        int fire = k_super && !k_super_used;
        k_super = 0;
        if (!fire) return 0;
        out->code = GUI_KEY_SUPER;
        out->ctrl = out->alt = out->shift = 0;
        return 1;
    }

    if (sc == 0x2A || sc == 0x36 || sc == 0x1D || sc == 0x38) {
        if (sc == 0x2A || sc == 0x36) k_shift = !rel;
        else if (sc == 0x1D)          k_ctrl  = !rel;
        else                          k_alt   = !rel;
        if (keyboard_layout_track(k_ctrl, k_alt, k_shift, 0)) {
            if (taskbar_vertical()) gui_invalidate_rect(taskbar_x(), H - 28, GUI_TASKBAR_W, 24);
            else gui_invalidate_rect(FLAG_X() - 2, taskbar_y(), FLAG_W + 4, GUI_TASKBAR_H);
        }
        return 0;
    }
    if (rel) return 0;
    if (k_super) k_super_used = 1;
    keyboard_layout_track(0, 0, 0, 1);
    if (sc == 0x3A)               { k_caps = !k_caps; return 0; }

    int code = 0;
    if (ext) {
        switch (sc) {
        case 0x48: code = GUI_KEY_UP;     break;
        case 0x50: code = GUI_KEY_DOWN;   break;
        case 0x4B: code = GUI_KEY_LEFT;   break;
        case 0x4D: code = GUI_KEY_RIGHT;  break;
        case 0x47: code = GUI_KEY_HOME;   break;
        case 0x4F: code = GUI_KEY_END;    break;
        case 0x53: code = GUI_KEY_DELETE; break;
        case 0x49: code = GUI_KEY_PGUP;   break;
        case 0x51: code = GUI_KEY_PGDN;   break;
        default: break;
        }
    }
    if (!code) {
        switch (sc) {
        case 0x0E: code = GUI_KEY_BACKSPACE; break;
        case 0x1C: code = GUI_KEY_ENTER;     break;
        case 0x0F: code = GUI_KEY_TAB;       break;
        case 0x01: code = GUI_KEY_ESC;       break;
        case 0x3E: code = GUI_KEY_F4;        break;
        default:
            if (sc < 128) {
                char c = keyboard_translate(sc, k_shift, k_caps, k_ctrl || k_alt);
                code = (unsigned char)c;
            }
            break;
        }
    }
    if (!code) return 0;

    out->code = code;
    out->ctrl = (uint8_t)k_ctrl;
    out->alt = (uint8_t)k_alt;
    out->shift = (uint8_t)k_shift;
    return 1;
}

static void cycle_windows(void) {
    for (int i = 0; i < norder; i++)
        if (win_visible(order[i])) { gui_window_focus(order[i]); return; }
}

static int ws_key(int code) {
    static const char sh[] = "!@#$%^&*(";
    if (code >= '1' && code <= '9') return code - '1';
    for (int i = 0; i < 9; i++) if (code == sh[i]) return i;
    return -1;
}

static gui_window_t *find_dir(gui_window_t *a, int dx, int dy) {
    int ax = a->x + a->w / 2, ay = a->y + a->h / 2;
    gui_window_t *best = 0;
    int bestd = 0x7FFFFFFF;
    for (int i = 0; i < GUI_MAX_WINDOWS; i++) {
        gui_window_t *w = &pool[i];
        if (!win_visible(w) || w == a) continue;
        int ddx = (w->x + w->w / 2) - ax, ddy = (w->y + w->h / 2) - ay;
        if (dx && ddx * dx <= 0) continue;
        if (dy && ddy * dy <= 0) continue;
        int along = dx ? iabs(ddx) : iabs(ddy);
        int perp  = dx ? iabs(ddy) : iabs(ddx);
        int d = along + 2 * perp;
        if (d < bestd) { bestd = d; best = w; }
    }
    return best;
}

static void handle_key(const gui_key_t *k) {
    gui_window_t *act = active_window();

    if (k->code == GUI_KEY_SUPER) { menu_toggle(); return; }
    if (k->ctrl && !k->alt && k->code == GUI_KEY_ESC) { menu_toggle(); return; }
    if (net_open && !k->ctrl && !k->alt) { net_key(k); return; }
    if (start_open && !k->ctrl && !k->alt) { menu_key(k); return; }

    if (k->alt && k->code == GUI_KEY_F4) { if (act) gui_window_request_close(act); return; }
    if (k->ctrl && !k->alt && (k->code == 'w' || k->code == 'W')) { if (act) gui_window_request_close(act); return; }
    if (k->alt && !k->ctrl && (k->code == 'm' || k->code == 'M')) { if (act) gui_window_minimize(act); return; }
    if (k->alt && !k->ctrl && k->code == GUI_KEY_ENTER)           { if (act) gui_window_toggle_maximize(act); return; }
    if (k->alt && !k->ctrl && (k->code == 'f' || k->code == 'F')) { if (act) gui_window_toggle_floating(act); return; }
    if (k->alt && k->code == GUI_KEY_TAB) { cycle_windows(); return; }

    if (k->alt && !k->ctrl) {
        int d = ws_key(k->code);
        if (d >= 0 && d < GUI_WORKSPACES) {
            if (k->shift) { if (act) gui_window_move_to_workspace(act, d); }
            else          gui_workspace_switch(d);
            return;
        }
    }

    if (k->ctrl && k->alt && (k->code == GUI_KEY_LEFT || k->code == GUI_KEY_RIGHT)) {
        gui_workspace_step(k->code == GUI_KEY_RIGHT ? 1 : -1);
        return;
    }

    if (k->alt && !k->ctrl && act &&
        (k->code == GUI_KEY_LEFT || k->code == GUI_KEY_RIGHT || k->code == GUI_KEY_UP || k->code == GUI_KEY_DOWN)) {
        int dx = (k->code == GUI_KEY_LEFT) ? -1 : (k->code == GUI_KEY_RIGHT) ? 1 : 0;
        int dy = (k->code == GUI_KEY_UP)   ? -1 : (k->code == GUI_KEY_DOWN)  ? 1 : 0;
        gui_window_t *t = find_dir(act, dx, dy);
        if (t) {
            if (k->shift && win_tiled(act) && win_tiled(t)) tile_swap(act, t);
            else if (!k->shift) gui_window_focus(t);
        }
        return;
    }

    if (k->ctrl && k->alt && (k->code == 't' || k->code == 'T')) { if (launcher) launcher(); return; }

    if (act && act->ops && act->ops->key) { act->ops->key(act, k, act->ctx); return; }
    if (k->code == GUI_KEY_ESC) quit_flag = 1;
}

static gui_window_t *window_at(int x, int y) {
    for (int i = norder - 1; i >= 0; i--) {
        if (!win_visible(order[i])) continue;
        if (in_rect(x, y, order[i]->x, order[i]->y, order[i]->w, order[i]->h)) return order[i];
    }
    return 0;
}

static widget_t *button_at(gui_window_t *win, int x, int y) {
    int lx = x - client_x(win), ly = y - client_y(win);
    for (int i = win->nwidgets - 1; i >= 0; i--) {
        widget_t *b = &win->widgets[i];
        if (b->used == W_BUTTON && in_rect(lx, ly, b->x, b->y, b->w, b->h)) return b;
    }
    return 0;
}

static void invalidate_widget(gui_window_t *win, const widget_t *b) {
    gui_invalidate_rect(client_x(win) + b->x, client_y(win) + b->y, b->w, b->h);
}

static void on_press(int x, int y) {
    if (ws_anim) return;
    if (start_open) {
        int mx, my, mw, mh;
        menu_rect(&mx, &my, &mw, &mh);
        if (in_rect(x, y, mx, my, mw, mh)) {
            int bx, by;
            pw_btn_rect(&bx, &by);
            if (pw_open) {
                int it = pw_item_at(x, y);
                if (it >= 0) { pw_do(it); return; }
                int qx, qy, qw, qh;
                pw_rect(&qx, &qy, &qw, &qh);
                pw_open = 0;
                inv_menu();
                if (in_rect(x, y, qx, qy, qw, qh) || in_rect(x, y, bx, by, PW_BTN, PW_BTN)) return;
                return;
            }
            if (in_rect(x, y, bx, by, PW_BTN, PW_BTN)) {
                pw_open = 1;
                pw_sel = 0;
                inv_menu();
                return;
            }
            menu_launch(menu_item_at(x, y));
            return;
        }
        if (!in_rect(x, y, start_btn_x(), start_btn_y(), start_btn_w(), start_btn_h()))
            menu_close();
    }

    if (net_mouse(x, y)) return;
    if (taskbar_click(x, y)) return;

    gui_window_t *win = window_at(x, y);
    if (!win) {
        /* клік по порожньому робочому столу — початок виділення рамкою */
        if (in_rect(x, y, desk_x0(), desk_y0(), desk_w(), desk_h())) {
            sel_pending = 1;
            sel_ax = x; sel_ay = y;
        }
        return;
    }
    gui_window_focus(win);

    if (y < win->y + BORDER + GUI_TITLE_H) {
        int ci = ctl_hit(win, x, y);
        if (ci == CTL_ARROW) { win->ctl_open = !win->ctl_open; gui_window_invalidate_title(win); return; }
        if (ci == CTL_CLOSE) { gui_window_request_close(win);   return; }
        if (ci == CTL_MIN)   { gui_window_minimize(win);        return; }
        if (ci == CTL_MAX)   { gui_window_toggle_floating(win); return; }   /* віконний режим */
        if (!win->maximized) {
            drag_win = win;
            drag_dx = x - win->x;
            drag_dy = y - win->y;
            drag_px = x;
            drag_py = y;
        }
        return;
    }

    if (win->resizable && !win->maximized && !win_tiled(win) &&
        in_rect(x, y, win->x + win->w - GRIP, win->y + win->h - GRIP, GRIP, GRIP)) {
        size_win = win;
        size_mx = x; size_my = y;
        size_w = win->w; size_h = win->h;
        return;
    }

    widget_t *b = button_at(win, x, y);
    if (b) {
        press_win = win;
        press_btn = b;
        invalidate_widget(win, b);
        return;
    }

    if (win->ops && win->ops->click)
        win->ops->click(win, x - client_x(win), y - client_y(win), win->ctx);

    if (win->used && win->ops && (win->ops->drag || win->ops->release)) {
        cap_win = win;
        cap_lx = x; cap_ly = y;
    }
}

static void on_release(int x, int y) {
    sel_end();

    gui_window_t *dw = drag_win;
    drag_win = 0;
    size_win = 0;

    if (dw && dw->used && dw->dragging) {
        gui_window_t *t = tile_at(x, y, dw);
        dw->dragging = 0;
        if (drop_target) { gui_window_invalidate(drop_target); drop_target = 0; }
        if (t) tile_swap(dw, t);
        else   tile_layout();
    }

    if (cap_win) {
        gui_window_t *cw = cap_win;
        cap_win = 0;
        if (cw->used && cw->ops && cw->ops->release)
            cw->ops->release(cw, x - client_x(cw), y - client_y(cw), cw->ctx);
    }

    if (!press_btn) return;
    gui_window_t *win = press_win;
    widget_t *b = press_btn;
    press_win = 0;
    press_btn = 0;

    invalidate_widget(win, b);
    if (win->used && button_at(win, x, y) == b && window_at(x, y) == win && b->fn) {
        b->fn(b->ctx);
        gui_window_invalidate_client(win);
    }
}

/* ---- зміна роздільності екрана ---- */
static const uint16_t res_all[][2] = {
    {640,480},{800,600},{1024,768},{1152,864},{1280,720},{1280,800},
    {1366,768},{1440,900},{1600,900},{1680,1050},{1920,1080}
};
#define RES_ALL_N ((int)(sizeof(res_all) / sizeof(res_all[0])))

int gui_resolution_get(int i, int *w, int *h) {
    int k = 0;
    for (int j = 0; j < RES_ALL_N; j++) {
        if (!bga_mode_ok(res_all[j][0], res_all[j][1])) continue;
        if (k++ == i) { if (w) *w = res_all[j][0]; if (h) *h = res_all[j][1]; return 1; }
    }
    return 0;
}

int gui_resolution_count(void) {
    int k = 0;
    for (int j = 0; j < RES_ALL_N; j++) if (bga_mode_ok(res_all[j][0], res_all[j][1])) k++;
    return k;
}

void gui_get_resolution(int *w, int *h) { if (w) *w = W; if (h) *h = H; }

void gui_request_resolution(int w, int h) { pend_w = w; pend_h = h; }

static void apply_resolution(int nw, int nh) {
    if (nw == W && nh == H) return;
    if (!bga_mode_ok((uint32_t)nw, (uint32_t)nh)) return;

    /* спершу нові буфери: якщо пам'яті не вистачає, режим не чіпаємо */
    uint32_t need = (uint32_t)nw * (uint32_t)nh;
    uint32_t *nb = (uint32_t *)kmalloc((size_t)need * 4u);
    if (!nb) return;
    uint32_t *nwl = (uint32_t *)kmalloc((size_t)need * 4u);   /* може бути 0 — тоді без шпалер */

    mouse_cursor_hide();                      /* ще старий режим і старий backbuffer */
    if (!bga_set_mode((uint32_t)nw, (uint32_t)nh)) {
        kfree(nb); if (nwl) kfree(nwl);
        mouse_cursor_show();
        return;
    }

    sel_end();
    start_open = pw_open = 0;
    net_open = net_pass_mode = 0; net_pass_len = 0; net_pass[0] = 0; net_msg[0] = 0;
    tb_ctx_open = 0;
    ws_anim = 0; ws_off = 0;
    drag_win = size_win = cap_win = 0;
    press_win = 0; press_btn = 0; drop_target = 0;

    kfree(back); if (wall) kfree(wall);
    back = nb; wall = nwl; buf_px = need;
    W = (int)framebuffer_width;
    H = (int)framebuffer_height;
    nrr = nfr = 0;

    have_wall = 0;
    if (wp_data) gui_set_wallpaper(wp_data, wp_size);

    for (int i = 0; i < GUI_MAX_WINDOWS; i++) {
        gui_window_t *w = &pool[i];
        if (!w->used) continue;
        w->anim = 0; w->pend_rs = 0; w->dragging = 0;
        if (win_tiled(w)) continue;               /* tiled перерахуються нижче */
        if (w->maximized) {
            w->x = desk_x0(); w->y = desk_y0(); w->w = desk_w(); w->h = desk_h();
        } else {
            if (w->w > desk_w()) w->w = desk_w();
            if (w->h > desk_h()) w->h = desk_h();
            if (w->x < desk_x0()) w->x = desk_x0();
            if (w->x + w->w > desk_x1()) w->x = desk_x1() - w->w;
            if (w->y < desk_y0()) w->y = desk_y0();
            if (w->y + w->h > desk_y1()) w->y = desk_y1() - w->h;
        }
        if (w->rw > desk_w()) w->rw = desk_w();
        if (w->rh > desk_h()) w->rh = desk_h();
        notify_resize(w);
    }
    for (int ws = 0; ws < GUI_WORKSPACES; ws++) tile_layout_ws(ws);

    fm_x = fm_y = -1;
    mouse_set_bounds(W, H);
    mouse_cursor_set_backing(back, W);
    mouse_cursor_show();
    gui_invalidate_all();
}

void gui_frame(void) {
    if (sleeping) { sleep_poll(); return; }
    if (pend_w) { int a = pend_w, b = pend_h; pend_w = pend_h = 0; apply_resolution(a, b); }

    gui_key_t k;
    for (int n = 0; n < 64; n++) {
        int r = kbd_poll(&k);
        if (r < 0) break;
        if (r > 0) handle_key(&k);
    }

    if (mouse_poll()) {
        const mouse_state_t *m = mouse_get();

        if (start_open) {
            if (pw_open) {
                int hp = pw_item_at(m->x, m->y);
                if (hp >= 0 && hp != pw_sel) { pw_sel = hp; inv_menu(); }
            } else {
                int hv = menu_item_at(m->x, m->y);
                if (hv >= 0 && hv != menu_sel) { menu_sel = hv; inv_menu(); }
            }
        }

#if GUI_FOCUS_FOLLOWS_MOUSE
        {
            int moved = (m->x != fm_x || m->y != fm_y);
            fm_x = m->x; fm_y = m->y;
            if (moved && !m->buttons && !start_open && !drag_win && !size_win && !cap_win) {
                gui_window_t *hw = window_at(m->x, m->y);
                if (hw && hw != active_window()) gui_window_focus(hw);
            }
        }
#endif

        if (m->pressed & MOUSE_BTN_RIGHT)
            taskbar_right_click(m->x, m->y);

        if (m->pressed & MOUSE_BTN_LEFT)
        {
            if (!tb_ctx_click(m->x, m->y))
                on_press(m->x, m->y);
        }
        if (drag_win && drag_win->used && (m->buttons & MOUSE_BTN_LEFT)) {
            gui_window_t *dw = drag_win;
            if (win_tiled(dw)) {
                if (!dw->dragging && iabs(m->x - drag_px) + iabs(m->y - drag_py) >= GUI_DRAG_FLOAT_PX) {
                    if (k_shift) {
                        dw->fx = dw->x; dw->fy = dw->y; dw->fw = dw->w; dw->fh = dw->h;
                        gui_window_set_floating(dw, 1);
                        drag_dx = m->x - dw->x;
                        drag_dy = m->y - dw->y;
                    } else {
                        dw->dragging = 1;
                        dw->anim = 0; dw->pend_rs = 0;
                        drag_dx = m->x - dw->x;
                        drag_dy = m->y - dw->y;
                    }
                }
                if (dw->dragging) tile_drag_to(dw, m->x - drag_dx, m->y - drag_dy, m->x, m->y);
            }
            if (!win_tiled(dw)) gui_window_move(dw, m->x - drag_dx, m->y - drag_dy);
        }

        if (size_win && (m->buttons & MOUSE_BTN_LEFT))
            gui_window_resize(size_win, size_w + (m->x - size_mx), size_h + (m->y - size_my));

        if (sel_pending && (m->buttons & MOUSE_BTN_LEFT))
            sel_move(m->x, m->y);

        if (cap_win && (m->buttons & MOUSE_BTN_LEFT) &&
            (m->x != cap_lx || m->y != cap_ly)) {
            cap_lx = m->x; cap_ly = m->y;
            if (cap_win->used && cap_win->ops && cap_win->ops->drag)
                cap_win->ops->drag(cap_win, m->x - client_x(cap_win),
                                   m->y - client_y(cap_win), cap_win->ctx);
        }

        if (m->wheel && !menu_wheel_at(m->x, m->y, m->wheel)) {
            gui_window_t *w = window_at(m->x, m->y);
            if (w && w->ops && w->ops->wheel) w->ops->wheel(w, m->wheel, w->ctx);
        }

        if (m->released & MOUSE_BTN_LEFT) on_release(m->x, m->y);
    }

    {
        int sw = tp_swipe_pop();
        if (sw) gui_workspace_step(GUI_WS_SWIPE_INVERT ? sw : -sw);
    }

    if ((++ticks & 0xFFFF) == 0) update_clock();
    for (int ti = 0; ti < GUI_MAX_WINDOWS; ti++) {
        gui_window_t *tw = &pool[ti];
        if (tw->used && tw->ops && tw->ops->tick) tw->ops->tick(tw, tw->ctx);
    }
    anim_step();
    flush();
}

void gui_run(void) {
    quit_flag = 0;
    flush();
    while (!quit_flag) { gui_frame(); sched_yield(); }
    mouse_cursor_hide();
    mouse_cursor_set_backing(0, 0);
}