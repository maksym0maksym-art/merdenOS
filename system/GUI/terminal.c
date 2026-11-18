#include <stdint.h>
#include "gui.h"
#include "../shell/shell.h"
#include "../shell/graphic/console.h"
#include "../setup/merden_cfg.h"            /* g_cfg.prompt / g_cfg.user / g_cfg.host */
#include "../../kernel/headers/usbfs.h"
#include "../../kernel/headers/schluder.h"
#include "../../standarts_lib/charset.h"
#include "clipboard.h"

#define TERM_MAX       3
#define TERM_COLS_MAX  240
#define TERM_LINES     300
#define INPUT_MAX      200
#define HIST_N         16

#define C_BG      0x101418
#define C_FG      0xE8E8E8
#define C_PROMPT  0x5AA9FF
#define C_CURSOR  0xE8E8E8
#define C_SEL     0xFFFFFF   /* фон виділення — білий */
#define C_SELTXT  0x101418   /* колір тексту всередині виділення (темний) */

/* кольори для не-Kali промптів (як у shell.c) */
#define C_NAME    0x55FF55
#define C_DIR     0x5555FF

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

/* ---------------------------------------------------------------- */
/*  Динамічний префікс промпта (те, що стоїть перед вводом)          */
/*  Будується build_prompt() за g_cfg.prompt                         */
/* ---------------------------------------------------------------- */
#define PFX_MAX 160
static char     pfx[PFX_MAX];
static uint32_t pfx_col[PFX_MAX];
static int      pfx_n;

typedef struct {
    int used;
    gui_window_t *win;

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

    int  sel_on, sel_drag;           /* є виділення / зараз тягнемо мишкою */
    int  a_line, a_col, b_line, b_col;   /* якір і поточний кінець (абсолютні рядки) */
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
/*  Побудова промпта за g_cfg.prompt                                 */
/* ---------------------------------------------------------------- */
static void pfx_add(const char *s, uint32_t c) {
    while (*s && pfx_n < PFX_MAX - 1) {
        pfx[pfx_n] = *s++;
        pfx_col[pfx_n++] = c;
    }
}

static void pfx_addc(char ch, uint32_t c) {
    if (pfx_n < PFX_MAX - 1) {
        pfx[pfx_n] = ch;
        pfx_col[pfx_n++] = c;
    }
}

/* 1 — стиль із двох рядків (Kali): окремий заголовок в історії + "└─>> " перед вводом */
static int prompt_has_header(void) {
    switch (g_cfg.prompt) {
    case PROMPT_CLASSIC:
    case PROMPT_MINIMAL:
    case PROMPT_BRACKET:
        return 0;
    default:
        return 1;
    }
}

static void build_prompt(void) {
    char dir[64];
    t_dir(dir, sizeof dir);
    pfx_n = 0;

    switch (g_cfg.prompt) {
    default:
    case PROMPT_KALI:
        pfx_addc(SP_BOX_BL, C_PROMPT);
        pfx_addc(SP_BOX_H,  C_PROMPT);
        pfx_addc('>',       C_PROMPT);
        pfx_addc('>',       C_PROMPT);
        pfx_addc(' ',       C_PROMPT);
        break;
    case PROMPT_CLASSIC:
        pfx_add(g_cfg.user, C_NAME);
        pfx_add("@", C_FG);
        pfx_add(g_cfg.host, C_NAME);
        pfx_add(":", C_FG);
        pfx_add(dir, C_DIR);
        pfx_add("$ ", C_FG);
        break;
    case PROMPT_MINIMAL:
        pfx_add(g_cfg.user, C_NAME);
        pfx_add(" > ", C_FG);
        break;
    case PROMPT_BRACKET:
        pfx_add("[", C_FG);
        pfx_add(g_cfg.user, C_NAME);
        pfx_add("@", C_FG);
        pfx_add(g_cfg.host, C_NAME);
        pfx_add(" ", C_FG);
        pfx_add(dir, C_DIR);
        pfx_add("]$ ", C_FG);
        break;
    }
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
    t->cur = 0;
    t->col = 0;
    t->scroll = 0;
    t->sel_on = t->sel_drag = 0;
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

/* Перший рядок промпта (в історії) для стилю Kali:  ┌──{user🌹host}-{usb1:/}
 * Для решти стилів заголовка немає — увесь промпт це префікс перед вводом. */
static void term_header(term_t *t) {
    if (!prompt_has_header()) return;

    char dir[64];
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

/* Префікс перед вводом (для відлуння введеної команди в історії) */
static void term_prefix(term_t *t) {
    build_prompt();
    for (int i = 0; i < pfx_n; i++) term_put(t, pfx[i], pfx_col[i]);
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

/* ---------------------------------------------------------------- */
/*  Виділення і буфер обміну                                         */
/* ---------------------------------------------------------------- */
static int view_top(term_t *t) {
    int top = (t->cur - t->scroll) - (t->rows - 1);
    return top < 0 ? 0 : top;
}

/* піксель (відносно клієнта) -> абсолютний рядок і колонка */
static void pos_from_xy(term_t *t, int x, int y, int *line, int *col) {
    int r = y < TPAD_Y ? 0 : (y - TPAD_Y) / CELL_H;
    if (r >= t->rows) r = t->rows - 1;
    int c = x < TPAD_X ? 0 : (x - TPAD_X) / CELL_W;
    if (c >= t->cols) c = t->cols - 1;
    if (c < 0) c = 0;

    int l = view_top(t) + r;
    int top_line = t->reading ? t->cur - 1 : t->cur;       /* рядок вводу теж можна виділяти */
    int oldest = t->cur - TERM_LINES + 1;
    if (oldest < 0) oldest = 0;
    if (l > top_line) l = top_line;
    if (l < oldest) l = oldest;
    *line = l; *col = c;
}

static void sel_norm(term_t *t, int *l1, int *c1, int *l2, int *c2) {
    int al = t->a_line, ac = t->a_col, bl = t->b_line, bc = t->b_col;
    if (al > bl || (al == bl && ac > bc)) {
        int tl = al, tc = ac; al = bl; ac = bc; bl = tl; bc = tc;
    }
    *l1 = al; *c1 = ac; *l2 = bl; *c2 = bc;
}

static int in_sel(int l, int c, int l1, int c1, int l2, int c2) {
    if (l < l1 || l > l2) return 0;
    if (l == l1 && c < c1) return 0;
    if (l == l2 && c > c2) return 0;
    return 1;
}

/* символ клітинки для копіювання; 0 — пропустити */
static char row_char(term_t *t, int l, int c) {
    if (l == t->cur && !t->reading) {
        int i = c - pfx_n;
        if (i < 0) return 0;                          /* сам префікс промпта не копіюємо */
        return i < t->len ? t->line[i] : ' ';
    }
    char ch = (char)(line_ptr(t, l)[c] >> 24);
    if (ch == SP_ROSE_L || ch == SP_ROSE_R) return 0;
    if (ch == SP_BOX_TL || ch == SP_BOX_BL) return '+';
    if (ch == SP_BOX_H) return '-';
    return ch;
}

static void term_copy(term_t *t) {
    if (!t->sel_on) return;
    build_prompt();
    int l1, c1, l2, c2;
    sel_norm(t, &l1, &c1, &l2, &c2);
    int oldest = t->cur - TERM_LINES + 1;
    if (oldest < 0) oldest = 0;
    if (l1 < oldest) { l1 = oldest; c1 = 0; }

    static char buf[CLIP_MAX];
    int n = 0;
    for (int l = l1; l <= l2 && n < CLIP_MAX - 2; l++) {
        int from = (l == l1) ? c1 : 0;
        int last = (l == l2) ? c2 : TERM_COLS_MAX - 1;
        while (last >= from && (row_char(t, l, last) == ' ' || row_char(t, l, last) == 0)) last--;
        for (int c = from; c <= last && n < CLIP_MAX - 2; c++) {
            char ch = row_char(t, l, c);
            if (ch) buf[n++] = ch;
        }
        if (l < l2) buf[n++] = '\n';
    }
    clip_set(buf, n);
}

static void term_paste(term_t *t) {
    int n;
    const char *s = clip_get(&n);
    for (int i = 0; i < n && t->len < INPUT_MAX; i++) {
        unsigned char ch = (unsigned char)s[i];
        if (ch == '\n' || ch == '\r' || ch == '\t') ch = ' ';   /* багаторядкове -> один рядок */
        if (!cs_printable(ch)) continue;
        for (int j = t->len; j > t->pos; j--) t->line[j] = t->line[j - 1];
        t->line[t->pos++] = (char)ch;
        t->len++;
    }
    t->line[t->len] = 0;
    t->hpos = -1;
    t->scroll = 0;
    t->sel_on = 0;
    inv_client(t);
}

static void draw_input(term_t *t, int x, int y, int cols) {
    int plen = pfx_n;
    int total = plen + t->len;
    int ci = plen + t->pos;
    int start = ci + 1 > cols ? ci + 1 - cols : 0;

    int s1 = 0, sc1 = 0, s2 = 0, sc2 = 0;
    if (t->sel_on) sel_norm(t, &s1, &sc1, &s2, &sc2);

    for (int i = start; i < total && i < start + cols; i++) {
        char ch = i < plen ? pfx[i] : t->line[i - plen];
        uint32_t col = i < plen ? pfx_col[i] : C_FG;
        if (t->sel_on && in_sel(t->cur, i, s1, sc1, s2, sc2)) {
            gui_draw_rect(x + (i - start) * CELL_W, y, CELL_W, CELL_H, C_SEL);
            col = C_SELTXT;
        }
        draw_cell(x + (i - start) * CELL_W, y, ch, col);
    }

    int cx = x + (ci - start) * CELL_W;
    gui_draw_rect(cx, y, CELL_W, CELL_H, C_CURSOR);
    if (ci < total) {
        char ch = ci < plen ? pfx[ci] : t->line[ci - plen];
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

static void term_paint(gui_window_t *w, int x, int y, int cw, int ch, void *ctx) {
    (void)w;
    term_t *t = (term_t *)ctx;

    build_prompt();                                  /* директорія/стиль могли змінитись */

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

    int s1 = 0, sc1 = 0, s2 = 0, sc2 = 0;
    if (t->sel_on) sel_norm(t, &s1, &sc1, &s2, &sc2);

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
            uint32_t col = ln[c] & 0xFFFFFF;
            if (t->sel_on && in_sel(abs, c, s1, sc1, s2, sc2)) {
                gui_draw_rect(x + c * CELL_W, ry, CELL_W, CELL_H, C_SEL);
                col = C_SELTXT;
            }
            char chr = (char)(ln[c] >> 24);
            draw_cell(x + c * CELL_W, ry, chr, col);
        }
    }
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

    /* вводимий рядок лишається в історії виводу (промпт — з поточною директорією до виконання) */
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
    term_header(t);                       /* тільки Kali: ┌──{user🌹host}-{dir}; решту малює draw_input */
    t->scroll = 0;
    inv_client(t);
}

static void term_key(gui_window_t *w, const gui_key_t *k, void *ctx) {
    (void)w;
    term_t *t = (term_t *)ctx;
    int code = k->code;

    /* поки програма працює: усі клавіші ігноруються, крім Ctrl+C (зупинка) */
    if (t->busy && !t->reading) {
        if (k->ctrl && (code == 'c' || code == 'C')) mpy_break_flag = 1;
        return;
    }
    if (k->ctrl && (code == 'v' || code == 'V')) { term_paste(t); return; }
    if (k->ctrl && (code == 'c' || code == 'C') && (t->sel_on || k->shift)) {
        if (t->sel_on) { term_copy(t); t->sel_on = 0; inv_client(t); }
        return;                       /* Ctrl+Shift+C без виділення нічого не робить */
    }

    if (t->reading && k->ctrl && (code == 'c' || code == 'C')) {   /* Ctrl+C на запиті введення */
        mpy_break_flag = 1; t->read_done = 1;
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

    int had_sel = t->sel_on;             /* набір тексту знімає виділення */
    t->sel_on = 0;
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

    if (was_scrolled || had_sel) inv_client(t);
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

static void term_click(gui_window_t *w, int x, int y, void *ctx) {
    (void)w;
    term_t *t = (term_t *)ctx;
    if (t->sel_on) { t->sel_on = 0; inv_client(t); }
    int l, c;
    pos_from_xy(t, x, y, &l, &c);
    t->a_line = t->b_line = l;
    t->a_col  = t->b_col  = c;
    t->sel_drag = 1;
}

static void term_drag(gui_window_t *w, int x, int y, void *ctx) {
    (void)w;
    term_t *t = (term_t *)ctx;
    if (!t->sel_drag) return;

    /* вихід за край вікна гортає буфер */
    int max = t->cur < TERM_LINES - t->rows ? t->cur : TERM_LINES - t->rows;
    if (y < TPAD_Y && t->scroll < max) t->scroll++;
    else if (y > TPAD_Y + t->rows * CELL_H && t->scroll > 0) t->scroll--;

    int l, c;
    pos_from_xy(t, x, y, &l, &c);
    if (l == t->b_line && c == t->b_col && t->sel_on) return;
    t->b_line = l; t->b_col = c;
    if (l != t->a_line || c != t->a_col) t->sel_on = 1;      /* просто клік виділення не створює */
    inv_client(t);
}

static void term_release(gui_window_t *w, int x, int y, void *ctx) {
    (void)w; (void)x; (void)y;
    ((term_t *)ctx)->sel_drag = 0;
}

static const gui_ops_t term_ops = {
    .paint  = term_paint,
    .resize = term_resize,
    .key    = term_key,
    .wheel  = term_wheel,
    .close  = term_close,
    .click   = term_click,
    .drag    = term_drag,
    .release = term_release,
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
    build_prompt();
    term_header(t);

    gui_window_set_resizable(win, 1);
    gui_window_set_ops(win, &term_ops, t);
    gui_window_focus(win);
    return win;
}