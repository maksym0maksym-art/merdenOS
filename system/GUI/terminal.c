#include <stdint.h>
#include "gui.h"
#include "../shell/shell.h"
#include "../shell/graphic/console.h"
#include "../../kernel/headers/usbfs.h"
#include "../../kernel/headers/schluder.h"
#include "../../standarts_lib/charset.h"
#include "../setup/merden_cfg.h"
#include "theme.h"

#define TERM_MAX       3
#define TERM_COLS_MAX  240
#define TERM_LINES     300
#define INPUT_MAX      200
#define HIST_N         16

/* Палітра терміналу береться з активної теми (theme.c) */
#define C_BG      (g_theme->term_bg)
#define C_FG      (g_theme->term_fg)
#define C_PROMPT  (g_theme->term_prompt)
#define C_CURSOR  (g_theme->term_prompt)

#define MK(ch, color) (((uint32_t)(uint8_t)(ch) << 24) | ((uint32_t)(color) & 0xFFFFFF))

/* ---------------------------------------------------------------- */
/*  Спеціальні "символи" комірки, які малюються вручну (не шрифтом)  */
/*  Коди 1..5 не конфліктують з \t (9), \n (10), \r (13)             */
/* ---------------------------------------------------------------- */
#define SP_ROSE_L  1     /* ліва половина троянди (8x18)  */
#define SP_ROSE_R  2     /* права половина троянди (8x18) */
#define SP_BOX_TL  3     /* ┌ */
#define SP_BOX_H   4     /* ─ */
#define SP_BOX_BL  5     /* └ */

#define TPAD_X   12                 /* відступ тексту від рамки зліва/справа */
#define TPAD_Y   8                  /* ... зверху/знизу */
#define LINE_GAP 4                  /* додатковий інтервал між рядками */
#define CELL_W GUI_CHAR_W
#define CELL_H (GUI_CHAR_H + LINE_GAP)

/* Друга рядок промпта:  └─>> <ввід>   — 5 клітинок */
#define PFX_LEN 5
static const char prompt_prefix[PFX_LEN] = { SP_BOX_BL, SP_BOX_H, '>', '>', ' ' };

/* Промт береться з g_cfg (user/host/prompt), так само як у текстовому шелі (shell_prompt). */
#define PFX_MAX   160
#define C_P_GREEN (g_theme->term_user)   /* user@host */
#define C_P_BLUE  (g_theme->term_dir)    /* директорія */

/* Картинка, вбудована у вивід терміналу (напр. логотип у fastfetch).
 * row — абсолютний номер рядка верхнього лівого кута; займає wc x hc клітинок. */
#define TERM_IMGS 4
typedef struct {
    int used;
    int row, col, wc, hc;
    int w, h;
    const uint32_t *px;              /* 0xAARRGGBB, не належить терміналу */
} term_img_t;

#define SEL_BG 0xFFFFFF              /* фон виділеного тексту — білий */
#define SEL_FG 0x000000              /* колір тексту на білому виділенні */

typedef struct {
    int used;
    gui_window_t *win;

    term_img_t img[TERM_IMGS];

    int sel_on;                      /* є непорожнє виділення */
    int sel_drag;                    /* ЛКМ затиснута */
    int sax, say, sbx, sby;          /* початок (anchor) і кінець: колонка, абсолютний рядок */

    uint32_t cells[TERM_LINES][TERM_COLS_MAX];
    int cur;                         /* абсолютний номер поточного рядка */
    int col;                         /* позиція виводу в ньому */
    int cols, rows;
    int scroll;                      /* на скільки рядків прогорнули назад (0 = внизу) */

    char line[INPUT_MAX + 1];
    int  len, pos;

    char hist[HIST_N][INPUT_MAX + 1];
    int  hcount, hhead;              /* hhead — куди писати наступний запис */
    int  hpos;                       /* -1 — не гортаємо історію */
    char saved[INPUT_MAX + 1];       /* що було набрано до гортання історії */

    int  reading;                    /* 1 — іде введення для Merden (in.text / in.number) */
    int  busy;                       /* 1 — у цьому вікні зараз виконується команда/програма */
    int  read_done;                  /* Enter натиснуто */
} term_t;

static term_t terms[TERM_MAX];
static term_t *sink_term;

/* Ctrl+C під час роботи програми (Python перевіряє цей прапорець) */
volatile int mpy_break_flag;

/* Python викликає це зсередини довгого циклу, щоб вікно терміналу малювалось і оновлювалось */
void mpy_refresh(void)
{
    if (sink_term) gui_frame();
}

/* ---------------------------------------------------------------- */
/*  Невеликі рядкові функції (щоб не залежати від stdio.h)           */
/* ---------------------------------------------------------------- */
static int t_eq(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

/* "usb0:/dir" без кінцевого пробілу, а без USB-диска — "/" */
static void t_dir(char *out, int n) {
    const char *d = usbfs_prompt();          /* "usb0:/dir " з пробілом в кінці, або "" */
    int len = 0;
    while (d[len] && len < n - 1) { out[len] = d[len]; len++; }
    while (len > 0 && out[len - 1] == ' ') len--;
    out[len] = 0;
    if (len == 0 && n > 1) { out[0] = '/'; out[1] = 0; }
}

/* ---------------------------------------------------------------- */
/*  Троянда 16x18 (дві клітинки). '.' — прозорий піксель             */
/* ---------------------------------------------------------------- */
static const char *const rose_rows[18] = {
    "................",
    "......llll......",
    "....llrrrrll....",
    "...lrrddddrrrl..",
    "..lrdddlllddrrl.",
    "..lrdlrrrrldrrl.",
    ".lrrdlrddrlddrrl",
    ".lrrrdlrrldrrrrl",
    ".lrrrrdlllddrrrl",
    "..lrrrrddddrrrl.",
    "...lrrrrrrrrrl..",
    ".....ddrrrdd....",
    "..ggg..GG..ggg..",
    "...gggg.GG.gggg.",
    "......ggGGgg....",
    ".......GG.......",
    ".......GG.......",
    ".......GG.......",
};

static uint32_t rose_color(char ch) {
    switch (ch) {
        case 'd': return 0x8B0A14;   /* тінь */
        case 'r': return 0xC8102E;   /* пелюстки */
        case 'l': return 0xFF4A4A;   /* світла кромка */
        case 'g': return 0x5FA02A;   /* листя */
        case 'G': return 0x2E6A12;   /* стебло */
    }
    return 0;
}

/* half: 0 — ліва, 1 — права. Оригінал 8x18 на половину масштабуємо до
 * CELL_W x CELL_H; однакові сусідні пікселі в рядку зливаємо в один rect. */
static void draw_rose_half(int x, int y, int half) {
    for (int r = 0; r < 18; r++) {
        const char *row = rose_rows[r] + half * 8;
        int y0 = r * CELL_H / 18, y1 = (r + 1) * CELL_H / 18;
        int c = 0;
        while (c < 8) {
            char ch = row[c];
            if (ch == '.') { c++; continue; }
            int e = c + 1;
            while (e < 8 && row[e] == ch) e++;
            int x0 = c * CELL_W / 8, x1 = e * CELL_W / 8;
            gui_draw_rect(x + x0, y + y0, x1 - x0, y1 - y0, rose_color(ch));
            c = e;
        }
    }
}

/* Малює одну клітинку: звичайний символ або спеціальний (рамка / троянда) */
static void draw_cell(int x, int y, char ch, uint32_t color) {
    switch (ch) {
        case ' ':
            return;
        case SP_ROSE_L:
            draw_rose_half(x, y, 0);
            return;
        case SP_ROSE_R:
            draw_rose_half(x, y, 1);
            return;
        case SP_BOX_H:                                   /* ─ */
            gui_draw_rect(x, y + CELL_H * 8 / 18, CELL_W, 2 * CELL_W / 8, color);
            return;
        case SP_BOX_TL:                                  /* ┌ */
            gui_draw_rect(x + 3 * CELL_W / 8, y + CELL_H * 8 / 18, CELL_W - 3 * CELL_W / 8, 2 * CELL_W / 8, color);
            gui_draw_rect(x + 3 * CELL_W / 8, y + CELL_H * 8 / 18, 2 * CELL_W / 8, CELL_H - CELL_H * 8 / 18, color);
            return;
        case SP_BOX_BL:                                  /* └ */
            gui_draw_rect(x + 3 * CELL_W / 8, y, 2 * CELL_W / 8, CELL_H * 8 / 18 + 2 * CELL_W / 8, color);
            gui_draw_rect(x + 3 * CELL_W / 8, y + CELL_H * 8 / 18, CELL_W - 3 * CELL_W / 8, 2 * CELL_W / 8, color);
            return;
        default:
            gui_draw_char(x, y + LINE_GAP / 2, ch, color);
    }
}

/* ---------------------------------------------------------------- */
/*  Буфер рядків                                                     */
/* ---------------------------------------------------------------- */
static uint32_t *line_ptr(term_t *t, int abs) { return t->cells[abs % TERM_LINES]; }

static void clear_line(term_t *t, int abs) {
    uint32_t *l = line_ptr(t, abs);
    for (int c = 0; c < TERM_COLS_MAX; c++) l[c] = MK(' ', C_FG);
}

static void term_clear(term_t *t) {
    for (int i = 0; i < TERM_LINES; i++) clear_line(t, i);
    for (int i = 0; i < TERM_IMGS; i++) t->img[i].used = 0;
    t->sel_on = t->sel_drag = 0;
    t->cur = 0;
    t->col = 0;
    t->scroll = 0;
}

static void term_newline(term_t *t) {
    t->cur++;
    t->col = 0;
    clear_line(t, t->cur);
}

static void term_put(term_t *t, char c, uint32_t color) {
    if (c == '\r') return;
    if (c == '\n') { term_newline(t); return; }
    if (c == '\t') {
        int n = 4 - (t->col % 4);
        while (n--) term_put(t, ' ', color);
        return;
    }
    if (!cs_printable((unsigned char)c) && !(c >= SP_ROSE_L && c <= SP_BOX_BL)) c = '?';

    int cols = t->cols < 1 ? 1 : (t->cols > TERM_COLS_MAX ? TERM_COLS_MAX : t->cols);
    if (t->col >= cols) term_newline(t);
    line_ptr(t, t->cur)[t->col++] = MK(c, color);
}

static void term_puts(term_t *t, const char *s, uint32_t color) {
    while (*s) term_put(t, *s++, color);
}

static int pfx_add(char *ch, uint32_t *co, int n, const char *s, uint32_t col) {
    while (*s && n < PFX_MAX) { ch[n] = *s++; co[n] = col; n++; }
    return n;
}

/* Kali — єдиний стиль із двома рядками; усі інші (і невідомі значення) — відповідно до shell_prompt() */
static int prompt_is_kali(void) {
    return g_cfg.prompt == PROMPT_KALI || g_cfg.prompt < 0 || g_cfg.prompt >= PROMPT_COUNT;
}

/* Частина промпта, що стоїть прямо перед вводом: символи й кольори. Повертає довжину. */
static int pfx_build(char *ch, uint32_t *co) {
    char dir[64];
    int n = 0;
    t_dir(dir, sizeof dir);

    if (prompt_is_kali()) {
        for (int i = 0; i < PFX_LEN; i++) { ch[n] = prompt_prefix[i]; co[n] = C_PROMPT; n++; }
        return n;
    }
    switch (g_cfg.prompt) {
    case PROMPT_CLASSIC:                       /* user@host:dir$  */
        n = pfx_add(ch, co, n, g_cfg.user, C_P_GREEN);
        n = pfx_add(ch, co, n, "@", C_FG);
        n = pfx_add(ch, co, n, g_cfg.host, C_P_GREEN);
        n = pfx_add(ch, co, n, ":", C_FG);
        n = pfx_add(ch, co, n, dir, C_P_BLUE);
        n = pfx_add(ch, co, n, "$ ", C_FG);
        break;
    case PROMPT_MINIMAL:                       /* user >  */
        n = pfx_add(ch, co, n, g_cfg.user, C_P_GREEN);
        n = pfx_add(ch, co, n, " > ", C_FG);
        break;
    case PROMPT_BRACKET:                       /* [user@host dir]$  */
        n = pfx_add(ch, co, n, "[", C_FG);
        n = pfx_add(ch, co, n, g_cfg.user, C_P_GREEN);
        n = pfx_add(ch, co, n, "@", C_FG);
        n = pfx_add(ch, co, n, g_cfg.host, C_P_GREEN);
        n = pfx_add(ch, co, n, " ", C_FG);
        n = pfx_add(ch, co, n, dir, C_P_BLUE);
        n = pfx_add(ch, co, n, "]$ ", C_FG);
        break;
    }
    return n;
}

/* Перший рядок промпта (в історії):  ┌──{user🌹host}-{usb1:/}   — лише для стилю Kali */
static void term_header(term_t *t) {
    char dir[64];
    if (!prompt_is_kali()) return;             /* інші стилі — один рядок, шапки нема */
    t_dir(dir, sizeof dir);

    term_put(t, SP_BOX_TL, C_PROMPT);
    term_put(t, SP_BOX_H,  C_PROMPT);
    term_put(t, SP_BOX_H,  C_PROMPT);
    term_puts(t, "{", C_PROMPT);
    term_puts(t, g_cfg.user, C_PROMPT);
    term_put(t, SP_ROSE_L, C_PROMPT);
    term_put(t, SP_ROSE_R, C_PROMPT);
    term_puts(t, g_cfg.host, C_PROMPT);
    term_puts(t, "}-{", C_PROMPT);
    term_puts(t, dir, C_FG);
    term_puts(t, "}", C_PROMPT);
    term_newline(t);
}

/* Рядок вводу промпта (для відлуння введеної команди в історії) */
static void term_prefix(term_t *t) {
    char ch[PFX_MAX]; uint32_t co[PFX_MAX];
    int n = pfx_build(ch, co);
    for (int i = 0; i < n; i++) term_put(t, ch[i], co[i]);
}

/* Сюди шел "друкує": console_puts_color() / console_putc() перенаправлені в це */
static void sink_fn(char c, uint32_t color) {
    if (sink_term) term_put(sink_term, c, color ? color : C_FG);
}

/* ---------------------------------------------------------------- */
/*  Перемальовування                                                 */
/* ---------------------------------------------------------------- */
static void inv_client(term_t *t) { gui_window_invalidate_client(t->win); }

static void inv_input_row(term_t *t) {
    if (t->scroll != 0) return;                     /* рядок вводу не видно */
    int x, y, cw, ch;
    gui_window_client(t->win, &x, &y, &cw, &ch);
    int rows = (ch - 2 * TPAD_Y) / CELL_H;
    if (rows < 1) rows = 1;
    int top = t->cur - (rows - 1);                  /* поки рядків мало, вивід іде від верху вікна */
    if (top < 0) top = 0;
    gui_invalidate_rect(x, y + TPAD_Y + (t->cur - top) * CELL_H, cw, CELL_H);
}

static void draw_input(term_t *t, int x, int y, int cols) {
    char pch[PFX_MAX]; uint32_t pco[PFX_MAX];
    int plen = pfx_build(pch, pco);
    int total = plen + t->len;
    int ci = plen + t->pos;
    int start = ci + 1 > cols ? ci + 1 - cols : 0;

    for (int i = start; i < total && i < start + cols; i++) {
        char ch = i < plen ? pch[i] : t->line[i - plen];
        draw_cell(x + (i - start) * CELL_W, y, ch, i < plen ? pco[i] : C_FG);
    }

    int cx = x + (ci - start) * CELL_W;
    gui_draw_rect(cx, y, CELL_W, CELL_H, C_CURSOR);
    if (ci < total) {
        char ch = ci < plen ? pch[ci] : t->line[ci - plen];
        draw_cell(cx, y, ch, C_BG);
    }
}

/* Рядок із запрошенням програми ("Яке твоє ім'я? ") + те, що користувач уже набрав */
static void draw_reading(term_t *t, int x, int y, int cols) {
    const uint32_t *ln = line_ptr(t, t->cur);
    int base = t->col < cols ? t->col : cols - 1;
    for (int c = 0; c < base; c++)
        draw_cell(x + c * CELL_W, y, (char)(ln[c] >> 24), ln[c] & 0xFFFFFF);

    for (int i = 0; i < t->len && base + i < cols; i++)
        draw_cell(x + (base + i) * CELL_W, y, t->line[i], C_FG);

    int ci = base + t->pos;
    if (ci >= cols) ci = cols - 1;
    int cx = x + ci * CELL_W;
    gui_draw_rect(cx, y, CELL_W, CELL_H, C_CURSOR);
    if (t->pos < t->len) draw_cell(cx, y, t->line[t->pos], C_BG);
}

/* ---------------------------------------------------------------- */
/*  Виділення мишею, копіювання (Ctrl+Shift+C), вставка (Ctrl+Shift+V) */
/* ---------------------------------------------------------------- */
/* Власний буфер обміну терміналу (без залежності від clipboard.c) */
#define CLIP_MAX 8192
static char term_clip_buf[CLIP_MAX];
static int  term_clip_len;

static void term_clip_set(const char *s, int n) {
    if (n > CLIP_MAX - 1) n = CLIP_MAX - 1;
    for (int i = 0; i < n; i++) term_clip_buf[i] = s[i];
    term_clip_buf[n] = 0;
    term_clip_len = n;
}

static const char *term_clip_get(int *n) { *n = term_clip_len; return term_clip_buf; }

static int term_top(const term_t *t) {              /* абсолютний номер верхнього видимого рядка */
    int top = (t->cur - t->scroll) - (t->rows - 1);
    return top < 0 ? 0 : top;
}

static int term_oldest(const term_t *t) {
    int o = t->cur - TERM_LINES + 1;
    return o < 0 ? 0 : o;
}

/* піксельні координати клієнтської області -> (абсолютний рядок, колонка) */
static void sel_point(const term_t *t, int x, int y, int *row, int *col) {
    int cols = t->cols < 1 ? 1 : t->cols;
    int c = x < TPAD_X ? 0 : (x - TPAD_X) / CELL_W;
    int r = y < TPAD_Y ? 0 : (y - TPAD_Y) / CELL_H;
    if (c >= cols) c = cols - 1;
    if (r >= t->rows) r = t->rows - 1;
    int a = term_top(t) + r;
    int lo = term_oldest(t), hi = t->cur - 1;       /* рядок вводу не виділяємо */
    if (a > hi) { a = hi; c = cols - 1; }
    if (a < lo) a = lo;
    *row = a; *col = c;
}

static int sel_has(const term_t *t, int a, int c) {
    if (!t->sel_on) return 0;
    int r0 = t->say, c0 = t->sax, r1 = t->sby, c1 = t->sbx;
    if (r1 < r0 || (r1 == r0 && c1 < c0)) {
        int tr = r0, tc = c0; r0 = r1; c0 = c1; r1 = tr; c1 = tc;
    }
    if (a < r0 || a > r1) return 0;
    if (a == r0 && c < c0) return 0;
    if (a == r1 && c > c1) return 0;
    return 1;
}

/* Копіює виділений текст у буфер обміну (хвостові пробіли рядків обрізаються) */
static void term_sel_copy(term_t *t) {
    if (!t->sel_on) return;
    int r0 = t->say, c0 = t->sax, r1 = t->sby, c1 = t->sbx;
    if (r1 < r0 || (r1 == r0 && c1 < c0)) {
        int tr = r0, tc = c0; r0 = r1; c0 = c1; r1 = tr; c1 = tc;
    }
    int lo = term_oldest(t);
    if (r0 < lo) { r0 = lo; c0 = 0; }
    int cols = t->cols < 1 ? 1 : (t->cols > TERM_COLS_MAX ? TERM_COLS_MAX : t->cols);

    static char buf[CLIP_MAX];
    int n = 0;
    for (int row = r0; row <= r1 && row < t->cur; row++) {
        const uint32_t *ln = line_ptr(t, row);
        int a = (row == r0) ? c0 : 0;
        int b = (row == r1) ? c1 : cols - 1;
        if (b >= cols) b = cols - 1;
        int start = n;
        for (int c = a; c <= b && n < CLIP_MAX - 2; c++) {
            unsigned char ch = (unsigned char)(ln[c] >> 24);
            if (ch == SP_ROSE_L || ch == SP_ROSE_R) continue;
            if (ch == SP_BOX_H) ch = '-';
            else if (ch == SP_BOX_TL || ch == SP_BOX_BL) ch = '+';
            else if (!cs_printable(ch)) ch = ' ';
            buf[n++] = (char)ch;
        }
        while (n > start && buf[n - 1] == ' ') n--;
        if (row < r1 && n < CLIP_MAX - 2) buf[n++] = '\n';
    }
    term_clip_set(buf, n);
}

static void term_paste(term_t *t) {
    int n;
    const char *s = term_clip_get(&n);
    int ins = 0;
    for (int i = 0; i < n && t->len < INPUT_MAX; i++) {
        unsigned char ch = (unsigned char)s[i];
        if (ch == '\r') continue;
        if (ch == '\n' || ch == '\t') ch = ' ';
        if (!cs_printable(ch)) continue;
        for (int j = t->len; j > t->pos; j--) t->line[j] = t->line[j - 1];
        t->line[t->pos++] = (char)ch;
        t->len++;
        t->line[t->len] = 0;
        ins = 1;
    }
    t->sel_on = 0;
    if (ins) { t->scroll = 0; t->hpos = -1; }
    gui_window_invalidate_client(t->win);
}

static void term_click(gui_window_t *w, int x, int y, void *ctx) {
    (void)w;
    term_t *t = (term_t *)ctx;
    int had = t->sel_on;
    t->sel_on = 0;
    t->sel_drag = 0;
    if (t->cur > 0) {
        sel_point(t, x, y, &t->say, &t->sax);
        t->sby = t->say; t->sbx = t->sax;
        t->sel_drag = 1;
    }
    if (had) gui_window_invalidate_client(t->win);
}

static void term_drag(gui_window_t *w, int x, int y, void *ctx) {
    (void)w;
    term_t *t = (term_t *)ctx;
    if (!t->sel_drag) return;

    int max = t->cur < TERM_LINES - t->rows ? t->cur : TERM_LINES - t->rows;
    if (y < TPAD_Y && t->scroll < max) t->scroll++;                          /* тягнемо вище — гортаємо назад */
    else if (y > TPAD_Y + t->rows * CELL_H && t->scroll > 0) t->scroll--;    /* нижче — вперед */

    int r, c;
    sel_point(t, x, y, &r, &c);
    int on = !(r == t->say && c == t->sax);
    if (r != t->sby || c != t->sbx || on != t->sel_on) {
        t->sby = r; t->sbx = c; t->sel_on = on;
        gui_window_invalidate_client(t->win);
    }
}

static void term_release(gui_window_t *w, int x, int y, void *ctx) {
    (void)w; (void)x; (void)y;
    term_t *t = (term_t *)ctx;
    if (!t->sel_drag) return;
    t->sel_drag = 0;
    if (t->sel_on) term_sel_copy(t);      /* як copyOnSelect у Windows Terminal */
}

/* ---------------------------------------------------------------- */
/*  Картинки у виводі                                                */
/* ---------------------------------------------------------------- */
/* Викликається з команди (напр. fastfetch), яку виконує це вікно: ставить картинку
 * в поточну позицію виводу й НЕ рухає курсор — викликач сам друкує wc пробілів
 * (або текст з відступом) і hc рядків. Повертає 0, якщо картинку показати не можна
 * (текстовий шел, вузьке вікно) — тоді викликач малює ASCII-варіант. */
int gui_terminal_put_image(const uint32_t *px, int w, int h, int wc, int hc) {
    term_t *t = sink_term;
    if (!t || !px || w <= 0 || h <= 0 || wc <= 0 || hc <= 0 || h < hc) return 0;
    if (t->col + wc > t->cols) return 0;

    int oldest = term_oldest(t), slot = -1, minrow = 0x7FFFFFFF, minslot = 0;
    for (int i = 0; i < TERM_IMGS; i++) {
        term_img_t *m = &t->img[i];
        if (m->used && m->row + m->hc <= oldest) m->used = 0;     /* уже пропала з історії */
        if (!m->used) { if (slot < 0) slot = i; }
        else if (m->row < minrow) { minrow = m->row; minslot = i; }
    }
    if (slot < 0) slot = minslot;

    term_img_t *m = &t->img[slot];
    m->used = 1; m->row = t->cur; m->col = t->col;
    m->wc = wc; m->hc = hc; m->w = w; m->h = h; m->px = px;
    return 1;
}

/* Малює картинки смугами по одному рядку клітинок — так вона не вилізає за межі
 * вікна, коли частково прогорнута. */
static void draw_images(term_t *t, int x, int y, int cols, int rows, int top) {
    for (int i = 0; i < TERM_IMGS; i++) {
        term_img_t *m = &t->img[i];
        if (!m->used || m->col + m->wc > cols) continue;
        for (int k = 0; k < m->hc; k++) {
            int abs = m->row + k;
            if (abs < top || abs >= top + rows || abs >= t->cur) continue;   /* поза видимою ділянкою */
            int sy0 = k * m->h / m->hc, sy1 = (k + 1) * m->h / m->hc;
            if (sy1 <= sy0) continue;
            gui_draw_image(x + m->col * CELL_W, y + (abs - top) * CELL_H,
                           m->wc * CELL_W, CELL_H,
                           m->px + (uint32_t)sy0 * (uint32_t)m->w, m->w, sy1 - sy0);
        }
    }
}

static void term_paint(gui_window_t *w, int x, int y, int cw, int ch, void *ctx) {
    (void)w;
    term_t *t = (term_t *)ctx;

    gui_draw_rect(x, y, cw, ch, C_BG);              /* фон на всю клієнтську область */
    x += TPAD_X; y += TPAD_Y; cw -= 2 * TPAD_X; ch -= 2 * TPAD_Y;   /* відступи від рамки */

    int cols = cw / CELL_W;
    if (cols > TERM_COLS_MAX) cols = TERM_COLS_MAX;
    if (cols < 1) cols = 1;
    int rows = ch / CELL_H;
    if (rows < 1) rows = 1;
    t->cols = cols;
    t->rows = rows;

    int cx, cy, cwid, chei;
    gui_get_clip(&cx, &cy, &cwid, &chei);

    int bottom = t->cur - t->scroll;
    int top = bottom - (rows - 1);
    if (top < 0) top = 0;
    int oldest = t->cur - TERM_LINES + 1;
    if (oldest < 0) oldest = 0;

    for (int r = 0; r < rows; r++) {
        int ry = y + r * CELL_H;
        if (ry + CELL_H <= cy || ry >= cy + chei) continue;      /* поза ділянкою, що перемальовується */

        int abs = top + r;
        if (abs == t->cur) {
            if (t->reading) draw_reading(t, x, ry, cols);
            else            draw_input(t, x, ry, cols);
            continue;
        }
        if (abs < oldest || abs > t->cur) continue;

        const uint32_t *ln = line_ptr(t, abs);
        for (int c = 0; c < cols; c++) {
            char chr = (char)(ln[c] >> 24);
            uint32_t col = ln[c] & 0xFFFFFF;
            if (sel_has(t, abs, c)) {
                gui_draw_rect(x + c * CELL_W, ry, CELL_W, CELL_H, SEL_BG);
                col = SEL_FG;                 /* темний текст на білому фоні */
            }
            draw_cell(x + c * CELL_W, ry, chr, col);
        }
    }

    draw_images(t, x, y, cols, rows, top);
}

/* ---------------------------------------------------------------- */
/*  Команди                                                          */
/* ---------------------------------------------------------------- */
/* Ці команди малюють на весь екран або чекають клавіші самі — у вікні вони зламали б картинку */
static const char *const blocked[] = { "gui", "mouse", "doge", "IDE", "IDE_debug", "interrput", 0 };

static void hist_add(term_t *t, const char *cmd) {
    if (!cmd[0]) return;
    int last = (t->hhead + HIST_N - 1) % HIST_N;
    if (t->hcount > 0 && t_eq(t->hist[last], cmd)) return;       /* підряд однакові не дублюємо */
    int i = 0;
    for (; cmd[i] && i < INPUT_MAX; i++) t->hist[t->hhead][i] = cmd[i];
    t->hist[t->hhead][i] = 0;
    t->hhead = (t->hhead + 1) % HIST_N;
    if (t->hcount < HIST_N) t->hcount++;
}

static const char *hist_get(term_t *t, int k) {        /* k = 0 — найновіший */
    return t->hist[(t->hhead + HIST_N - 1 - k) % HIST_N];
}

static void run_command(term_t *t, const char *text) {
    char cmd[INPUT_MAX + 2];
    int n = 0;
    while (*text == ' ') text++;
    for (; text[n] && n < INPUT_MAX; n++) cmd[n] = text[n];
    while (n > 0 && cmd[n - 1] == ' ') n--;
    cmd[n] = 0;
    if (!n) return;

    char word[24];
    int w = 0;
    while (cmd[w] && cmd[w] != ' ' && w < 23) { word[w] = cmd[w]; w++; }
    word[w] = 0;

    if (t_eq(word, "clear") || t_eq(word, "cls")) { term_clear(t); return; }
    if (t_eq(word, "exit")) { gui_window_close(t->win); return; }

    if (t_eq(word, "edit")) {                          /* редактор відкривається окремим вікном */
        const char *arg = cmd + w;
        while (*arg == ' ') arg++;
        if (!*arg) { term_puts(t, "Usage: edit <filename>\n", C_FG); return; }
        char eb[300];
        if (!gui_editor_open(usbfs_edit_path(arg, eb, sizeof eb))) term_puts(t, "edit: no free editor windows\n", 0xFFB04A);
        return;
    }

    for (int i = 0; blocked[i]; i++) {
        if (t_eq(word, blocked[i])) {
            term_puts(t, word, C_FG);
            term_puts(t, ": needs the full screen. Press Exit on the taskbar and run it in the shell.\n", 0xFFB04A);
            return;
        }
    }

    sink_term = t;
    t->busy = 1;
    console_set_sink(sink_fn);
    shell_execute_command(cmd);
    console_set_sink(0);
    t->busy = 0;
    sink_term = 0;
}

/* ---------------------------------------------------------------- */
/*  Клавіатура                                                       */
/* ---------------------------------------------------------------- */
static void set_line(term_t *t, const char *s) {
    int n = 0;
    for (; s[n] && n < INPUT_MAX; n++) t->line[n] = s[n];
    t->line[n] = 0;
    t->len = t->pos = n;
}

static void term_enter(term_t *t) {
    char cmd[INPUT_MAX + 1];
    int n = 0;
    for (; n < t->len; n++) cmd[n] = t->line[n];
    cmd[n] = 0;

    /* вводимий рядок лишається в історії виводу */
    term_prefix(t);
    term_puts(t, cmd, C_FG);
    term_newline(t);

    t->len = t->pos = 0;
    t->line[0] = 0;
    t->hpos = -1;

    hist_add(t, cmd);
    run_command(t, cmd);
    if (!t->used) return;                 /* команда exit закрила вікно */

    if (t->col > 0) term_newline(t);      /* промпт завжди з нового рядка */
    term_header(t);                       /* шапка промпта (лише Kali); рядок вводу малює draw_input */
    t->scroll = 0;
    inv_client(t);
}

static void term_key(gui_window_t *w, const gui_key_t *k, void *ctx) {
    (void)w;
    term_t *t = (term_t *)ctx;
    int code = k->code;

    /* Ctrl+Shift+C — копіювати виділене (працює завжди) */
    if (k->ctrl && k->shift && (code == 'c' || code == 'C')) {
        term_sel_copy(t);
        return;
    }

    /* поки програма працює: усі клавіші ігноруються, крім Ctrl+C (зупинка) */
    if (t->busy && !t->reading) {
        if (k->ctrl && (code == 'c' || code == 'C')) mpy_break_flag = 1;
        return;
    }
    if (t->reading && k->ctrl && (code == 'c' || code == 'C')) {   /* Ctrl+C на запиті введення */
        mpy_break_flag = 1; t->read_done = 1;
        return;
    }

    /* Ctrl+Shift+V — вставити в рядок вводу */
    if (k->ctrl && k->shift && (code == 'v' || code == 'V')) {
        term_paste(t);
        return;
    }

    if (t->reading && (k->ctrl || code == GUI_KEY_UP || code == GUI_KEY_DOWN ||
                       code == GUI_KEY_PGUP || code == GUI_KEY_PGDN))
        return;                           /* під час введення для програми — тільки редагування рядка */

    if (k->ctrl) {
        if (code == 'l' || code == 'L') {
            term_clear(t);
            term_header(t);
            inv_client(t);
        }
        else if (code == 'c' || code == 'C') {
            term_prefix(t);
            term_puts(t, t->line, C_FG);
            term_puts(t, "^C\n", C_FG);
            term_header(t);
            t->len = t->pos = 0; t->line[0] = 0; t->hpos = -1; t->scroll = 0;
            inv_client(t);
        }
        return;
    }

    if (code == GUI_KEY_PGUP || code == GUI_KEY_PGDN) {
        int step = t->rows > 2 ? t->rows - 1 : 1;
        int max = t->cur < TERM_LINES - t->rows ? t->cur : TERM_LINES - t->rows;
        int ns = t->scroll + (code == GUI_KEY_PGUP ? step : -step);
        if (ns < 0) ns = 0;
        if (ns > max) ns = max;
        if (ns != t->scroll) { t->scroll = ns; inv_client(t); }
        return;
    }

    if (t->sel_on) {                      /* будь-яка клавіша знімає виділення */
        t->sel_on = 0;
        t->sel_drag = 0;
        inv_client(t);
    }

    int was_scrolled = t->scroll != 0;
    if (was_scrolled) t->scroll = 0;

    int edited = 0;
    if (code == GUI_KEY_ENTER) {
        if (t->reading) { t->read_done = 1; return; }
        term_enter(t);
        return;
    } else if (code == GUI_KEY_BACKSPACE) {
        if (t->pos > 0) {
            for (int i = t->pos - 1; i < t->len; i++) t->line[i] = t->line[i + 1];
            t->pos--; t->len--; edited = 1;
        }
    } else if (code == GUI_KEY_DELETE) {
        if (t->pos < t->len) {
            for (int i = t->pos; i < t->len; i++) t->line[i] = t->line[i + 1];
            t->len--; edited = 1;
        }
    } else if (code == GUI_KEY_LEFT)  { if (t->pos > 0)      { t->pos--; edited = 1; } }
    else if   (code == GUI_KEY_RIGHT) { if (t->pos < t->len) { t->pos++; edited = 1; } }
    else if   (code == GUI_KEY_HOME)  { if (t->pos != 0)     { t->pos = 0; edited = 1; } }
    else if   (code == GUI_KEY_END)   { if (t->pos != t->len){ t->pos = t->len; edited = 1; } }
    else if   (code == GUI_KEY_UP) {
        if (t->hpos + 1 < t->hcount) {
            if (t->hpos < 0) { for (int i = 0; i <= t->len; i++) t->saved[i] = t->line[i]; }
            t->hpos++;
            set_line(t, hist_get(t, t->hpos));
            edited = 1;
        }
    } else if (code == GUI_KEY_DOWN) {
        if (t->hpos >= 0) {
            t->hpos--;
            set_line(t, t->hpos < 0 ? t->saved : hist_get(t, t->hpos));
            edited = 1;
        }
    } else if (code < 256 && cs_printable(code)) {
        if (t->len < INPUT_MAX) {
            for (int i = t->len; i > t->pos; i--) t->line[i] = t->line[i - 1];
            t->line[t->pos++] = (char)code;
            t->len++;
            t->line[t->len] = 0;
            edited = 1;
        }
    }

    if (was_scrolled) inv_client(t);
    else if (edited)  inv_input_row(t);
}

static void term_wheel(gui_window_t *w, int delta, void *ctx) {
    (void)w;
    term_t *t = (term_t *)ctx;
    int max = t->cur < TERM_LINES - t->rows ? t->cur : TERM_LINES - t->rows;
    int ns = t->scroll + delta * 3;
    if (ns < 0) ns = 0;
    if (ns > max) ns = max;
    if (ns != t->scroll) { t->scroll = ns; inv_client(t); }
}

static void term_resize(gui_window_t *w, int cw, int ch, void *ctx) {
    (void)w;
    term_t *t = (term_t *)ctx;
    t->cols = (cw - 2 * TPAD_X) / CELL_W > TERM_COLS_MAX ? TERM_COLS_MAX : ((cw - 2 * TPAD_X) / CELL_W < 1 ? 1 : (cw - 2 * TPAD_X) / CELL_W);
    t->rows = (ch - 2 * TPAD_Y) / CELL_H < 1 ? 1 : (ch - 2 * TPAD_Y) / CELL_H;
}

static void term_close(gui_window_t *w, void *ctx) {
    (void)w;
    term_t *t = (term_t *)ctx;
    t->used = 0;
    t->win = 0;
}

static const gui_ops_t term_ops = {
    .paint  = term_paint,
    .resize = term_resize,
    .key    = term_key,
    .wheel  = term_wheel,
    .click  = term_click,
    .drag   = term_drag,
    .release = term_release,
    .close  = term_close,
};

/* ---------------------------------------------------------------- */
/*  Введення для програми (Merden in.text / in.number)               */
/* ---------------------------------------------------------------- */
/* Викликається зсередини команди, яку виконує це вікно. Крутить цикл GUI,
 * поки користувач не натисне Enter. Повертає довжину рядка або -1, якщо
 * команду запущено не з GUI-терміналу (тоді працює текстовий шел). */
int gui_terminal_read_line(char *buf, int max) {
    term_t *t = sink_term;
    if (!t) return -1;

    char sv_line[INPUT_MAX + 1];
    int sv_len = t->len, sv_pos = t->pos, sv_hpos = t->hpos;
    for (int i = 0; i <= INPUT_MAX; i++) sv_line[i] = t->line[i];

    t->len = t->pos = 0;
    t->line[0] = 0;
    t->hpos = -1;
    t->scroll = 0;
    t->reading = 1;
    t->read_done = 0;
    inv_client(t);

    while (!t->read_done && t->used) {
        gui_frame();
        sched_yield();
    }

    int n = 0;
    if (t->used) {
        while (t->line[n] && n < max - 1) { buf[n] = t->line[n]; n++; }
        term_puts(t, t->line, C_FG);        /* введене лишається у виводі */
        term_newline(t);
    }
    buf[n] = 0;

    t->reading = 0;
    if (t->used) {
        for (int i = 0; i <= INPUT_MAX; i++) t->line[i] = sv_line[i];
        t->len = sv_len; t->pos = sv_pos; t->hpos = sv_hpos;
        inv_client(t);
    }
    return n;
}

/* ---------------------------------------------------------------- */
/*  Відкриття                                                        */
/* ---------------------------------------------------------------- */
gui_window_t *gui_terminal_open(void) {
    int slot = -1, opened = 0;
    for (int i = 0; i < TERM_MAX; i++) {
        if (terms[i].used) opened++;
        else if (slot < 0) slot = i;
    }
    if (slot < 0) return 0;

    gui_window_t *win = gui_window_create(50 + opened * 30, 40 + opened * 30, 70 * CELL_W + 2 * TPAD_X + 4, 20 * CELL_H + 2 * TPAD_Y + GUI_TITLE_H + 4, "Terminal");

    if (win)
        gui_window_set_icon(win, GUI_ICON_TERMINAL);
    if (!win) return 0;

    term_t *t = &terms[slot];
    t->used = 1;
    t->win = win;
    term_clear(t);
    t->len = t->pos = 0;
    t->line[0] = 0;
    t->hcount = t->hhead = 0;
    t->hpos = -1;

    int cw, ch;
    gui_window_client(win, 0, 0, &cw, &ch);
    t->cols = (cw - 2 * TPAD_X) / CELL_W > TERM_COLS_MAX ? TERM_COLS_MAX : (cw - 2 * TPAD_X) / CELL_W;
    t->rows = (ch - 2 * TPAD_Y) / CELL_H;

    sink_term = t;
    console_set_sink(sink_fn);
    welcome_to_Merden();
    console_set_sink(0);
    sink_term = 0;
    if (t->col > 0) term_newline(t);
    term_header(t);

    gui_window_set_resizable(win, 1);
    gui_window_set_ops(win, &term_ops, t);
    gui_window_focus(win);
    return win;
}

/* Зміна теми: колір клітинки зберігається в самій клітинці, тому вже надрукований текст
 * лишився б зі старими кольорами. Замінюємо старі кольори теми на нові (одним проходом,
 * тож ланцюжки A->B, B->C неможливі). Явні кольори команд (червоний у fetch тощо) не чіпаємо. */
void gui_terminal_retheme(const theme_t *o, const theme_t *n)
{
    uint32_t from[4] = { o->term_fg, o->term_prompt, o->term_user, o->term_dir };
    uint32_t to[4]   = { n->term_fg, n->term_prompt, n->term_user, n->term_dir };

    for (int i = 0; i < TERM_MAX; i++) {
        if (!terms[i].used) continue;
        for (int y = 0; y < TERM_LINES; y++) {
            uint32_t *row = terms[i].cells[y];
            for (int x = 0; x < TERM_COLS_MAX; x++) {
                uint32_t col = row[x] & 0xFFFFFF;
                for (int k = 0; k < 4; k++) {
                    if (col == from[k]) { row[x] = (row[x] & 0xFF000000u) | to[k]; break; }
                }
            }
        }
    }
}