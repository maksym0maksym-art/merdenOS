#include <stdint.h>
#include "gui.h"
#include "explorer.h"
#include "../../kernel/headers/usbfs.h"
#include "../../kernel/headers/ram_files.h"
#include "../../kernel/headers/klog.h"
#include "../../kernel/headers/memory.h"
#include "../../standarts_lib/charset.h"

/* Розмітка розрахована на шрифт 8x18. */
#define gui_draw_text(x, y, s, c)  gui_draw_text_font((x), (y), (s), (c), FONT_DEFAULT)
#define CW 8
#define CH 18

/* Провідник файлів.
 *   бічна панель (ліворуч / праворуч / прихована): диски, місце, буфер обміну;
 *   три вигляди: Деталі, Список, Іконки; сортування за назвою / розміром / типом;
 *   копіювання, вирізання, вставка файлів між RAM-диском і флешками;
 *   клік по шляху вгорі — перехід у цю папку; набір літер — швидкий пошук у папці;
 *   подвійний клік / Enter — відкрити, Backspace — вгору, Delete (двічі) — видалити.
 * Гарячі клавіші: Ctrl+C / X / V, Ctrl+N (файл), Ctrl+D (папка), Ctrl+R (перейменувати),
 *                 Ctrl+L (вигляд), Ctrl+B (бічна панель), Ctrl+S (сортування). */

void gui_window_set_icon(gui_window_t *win, int icon);   /* gui.c */

#define MAXE        256
#define MAX_DRIVES  3
#define PATH_MAX_   256
#define COPY_MAX    (8u << 20)           /* найбільший файл, що копіюється */

/* ---------- розміри ---------- */
#define TB_H        40
#define PATH_H      32
#define HDR_H       26
#define STAT_H      28
#define INPUT_H     36
#define SB_W        176
#define SCR_W       10
#define DBL_MS      600

/* ---------- кольори: тепла темна тема, панелі = RGB(31, 26, 15) ---------- */
#define C_PANEL     0x1F1A0F      /* (31, 26, 15) — тулбар, бічна панель, рядок стану */
#define C_BG        0x17130B      /* фон списку */
#define C_BAR       0x2A2315      /* адресний рядок, заголовок таблиці */
#define C_LINE      0x3D3322      /* тонкі розділювачі */
#define C_SEL       0x6B5726      /* виділення */
#define C_SEL_DIM   0x3E331B
#define C_ACCENT    0xD4AF37      /* золото — як рамка вікон */
#define C_TEXT      0xF0E8D8
#define C_DIM       0xA39A85
#define C_ERR       0xFF8A7A
#define C_OK        0x9ADC9A
#define C_BTN       0x372D1A
#define C_BTN_OFF   0x261F12
#define C_BTN_ON    0xD4AF37      /* активна кнопка / сегмент */
#define C_ON_TEXT   0x1F1A0F
#define C_FOLDER    0xF2C94C
#define C_FOLDER_D  0xB8922A
#define C_PAGE      0xE9E2D2
#define C_PAGE_D    0xB9B09A

enum { M_NONE = 0, M_NEW_DIR, M_NEW_FILE, M_RENAME };
enum { V_DETAILS = 0, V_LIST, V_ICONS, V_COUNT };
enum { SIDE_LEFT = 0, SIDE_RIGHT, SIDE_HIDDEN, SIDE_COUNT };
enum { SORT_NAME = 0, SORT_SIZE, SORT_TYPE, SORT_COUNT };
enum { B_UP = 0, B_REFRESH, B_NEWDIR, B_NEWFILE, B_RENAME, B_DELETE, B_COPY, B_CUT, B_PASTE, B_COUNT };
enum { K_FOLDER = 0, K_FILE, K_CODE, K_PY, K_MRD, K_TEXT, K_HTML, K_IMAGE, K_BIN };

static const char *const btn_label[B_COUNT] = { "Up", "Refresh", "New folder", "New file", "Rename", "Delete", "Copy", "Cut", "Paste" };
static const char *const view_label[V_COUNT] = { "Details", "List", "Icons" };
static const char *const side_label[SIDE_COUNT] = { "Side: Left", "Side: Right", "Side: Off" };
static const char *const sort_label[SORT_COUNT] = { "Name", "Size", "Type" };

/* налаштування живуть, поки працює система (переживають закриття вікна) */
static int g_view = V_DETAILS, g_side = SIDE_LEFT, g_sort = SORT_NAME, g_desc = 0;

typedef struct { int x, y, w, h; } rect_t;

typedef struct {
    gui_window_t *win;
    int  drive;                         /* -1 — RAM-диск, інакше номер usbN: / hdN: */
    char path[PATH_MAX_];               /* "/" або "/dir/sub" */
    int  n, sel, top;                   /* top — перший видимий РЯДОК сітки */
    int  mode;
    char nbuf[100]; int nlen;
    int  armed;
    char msg[112]; int msg_err;
    uint32_t last_ms; int last_row;
    int  cw, ch;
    int  dn; int dnum[MAX_DRIVES]; char dlabel[MAX_DRIVES][24];
    uint32_t free_kb, total_kb; int have_space;
    int  sb_drag;
    char ta[20]; int ta_len; uint32_t ta_ms;     /* швидкий пошук набором літер */
} ex_t;

static ex_t X;
static usbfs_entry_t ents[MAXE];
static uint16_t order[MAXE];

static struct { int valid, cut, drive, is_dir; char path[PATH_MAX_]; char name[256]; uint32_t size; } clip;

/* ---------- рядки ---------- */
static int s_len(const char *s) { int n = 0; while (s[n]) n++; return n; }
static void s_copy(char *d, int sz, const char *s) { int i = 0; while (s[i] && i < sz - 1) { d[i] = s[i]; i++; } d[i] = 0; }
static int s_eq(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }
static char lower(char c) { return (char)cs_lower((unsigned char)c); }
static int ci_cmp(const char *a, const char *b) {
    while (*a && *b) {
        char x = lower(*a), y = lower(*b);
        if (x != y) return (unsigned char)x < (unsigned char)y ? -1 : 1;
        a++; b++;
    }
    return (unsigned char)lower(*a) - (unsigned char)lower(*b);
}
static void s_cat(char *d, int sz, const char *s) { int n = s_len(d); s_copy(d + n, sz - n, s); }

static void put_u(char *d, int sz, uint32_t v) {
    char t[12]; int n = 0;
    if (!v) t[n++] = '0';
    while (v) { t[n++] = (char)('0' + v % 10); v /= 10; }
    int l = s_len(d);
    while (n && l < sz - 1) d[l++] = t[--n];
    d[l] = 0;
}

static void set_msg(const char *m, int err) { s_copy(X.msg, sizeof X.msg, m); X.msg_err = err; }
static void clear_msg(void) { X.msg[0] = 0; X.msg_err = 0; }
static void fail_msg(const char *what, int rc) {
    char m[112];
    s_copy(m, sizeof m, what);
    s_cat(m, sizeof m, ": ");
    s_cat(m, sizeof m, rc >= 0 ? "error" : usbfs_strerror(rc));
    set_msg(m, 1);
}

static void size_text(uint32_t sz, char *out) {
    out[0] = 0;
    if (sz < 1024) { put_u(out, 16, sz); s_cat(out, 16, " B"); }
    else if (sz < (1u << 20)) { put_u(out, 16, sz >> 10); s_cat(out, 16, " KB"); }
    else if (sz < (1u << 30)) { put_u(out, 16, sz >> 20); s_cat(out, 16, " MB"); }
    else { put_u(out, 16, sz >> 30); s_cat(out, 16, " GB"); }
}

static void kb_text(uint32_t kb, char *out) {
    out[0] = 0;
    if (kb < 1024) { put_u(out, 16, kb); s_cat(out, 16, " KB"); }
    else if (kb < (1u << 20)) { put_u(out, 16, kb >> 10); s_cat(out, 16, " MB"); }
    else { put_u(out, 16, kb >> 20); s_cat(out, 16, " GB"); }
}



static int ends_ci(const char *n, const char *ext) {      /* ext з крапкою: ".png" */
    int l = s_len(n), e = s_len(ext);
    if (l <= e) return 0;
    for (int i = 0; i < e; i++) if (lower(n[l - e + i]) != ext[i]) return 0;
    return 1;
}
static const char *ext_of(const char *n) {
    int l = s_len(n);
    for (int i = l - 1; i > 0; i--) { if (n[i] == '.') return n + i + 1; if (n[i] == '/') break; }
    return "";
}

static int icon_kind(const usbfs_entry_t *e) {
    if (e->is_dir) return K_FOLDER;
    const char *n = e->name;
    if (ends_ci(n, ".c") || ends_ci(n, ".h") || ends_ci(n, ".cxx") || ends_ci(n, ".cpp") || ends_ci(n, ".hxx") || ends_ci(n, ".asm") || ends_ci(n, ".js")) return K_CODE;
    if (ends_ci(n, ".py")) return K_PY;
    if (ends_ci(n, ".mrd")) return K_MRD;
    if (ends_ci(n, ".txt") || ends_ci(n, ".md") || ends_ci(n, ".log") || ends_ci(n, ".cfg") || ends_ci(n, ".ini") || ends_ci(n, ".csv")) return K_TEXT;
    if (ends_ci(n, ".html") || ends_ci(n, ".htm") || ends_ci(n, ".css")) return K_HTML;
    if (ends_ci(n, ".png") || ends_ci(n, ".bmp") || ends_ci(n, ".jpg") || ends_ci(n, ".jpeg") || ends_ci(n, ".gif") || ends_ci(n, ".svg")) return K_IMAGE;
    if (ends_ci(n, ".mexe") || ends_ci(n, ".bin") || ends_ci(n, ".exe") || ends_ci(n, ".img") || ends_ci(n, ".iso")) return K_BIN;
    return K_FILE;
}

static void type_text(const usbfs_entry_t *e, char *out, int sz) {
    out[0] = 0;
    if (e->is_dir) { s_copy(out, sz, "Folder"); return; }
    const char *x = ext_of(e->name);
    if (!*x || s_len(x) > 5) { s_copy(out, sz, "File"); return; }
    for (int i = 0; x[i] && i < sz - 6; i++) { char c = x[i]; if (c >= 'a' && c <= 'z') c = (char)(c - 32); out[i] = c; out[i + 1] = 0; }
    s_cat(out, sz, " file");
}

/* ---------- шляхи ---------- */
static void drive_prefix(int drive, char *out, int sz) {          /* "usb0:" / "hd0:" / "ram:" */
    out[0] = 0;
    if (drive < 0) { s_copy(out, sz, "ram:"); return; }
    char nm[20];
    if (usbfs_drive_name(drive, nm, sizeof nm) > 0) s_copy(out, sz, nm);
    else { s_copy(out, sz, "usb"); put_u(out, sz, (uint32_t)drive); }
    s_cat(out, sz, ":");
}

static void join(char *out, int sz, const char *dir, const char *name) {
    s_copy(out, sz, dir);
    if (!s_eq(dir, "/")) s_cat(out, sz, "/");
    s_cat(out, sz, name);
}

/* повний шлях для редактора / usbfs_read: "usb0:/dir/file"; для RAM-диска — просто ім'я */
static void full_path(char *out, int sz, int drive, const char *dir, const char *name) {
    if (drive < 0) { s_copy(out, sz, name); return; }
    char p[PATH_MAX_ + 4];
    join(p, sizeof p, dir, name);
    drive_prefix(drive, out, sz);
    s_cat(out, sz, p);
}

static void path_up(void) {
    int l = s_len(X.path);
    while (l > 1 && X.path[l - 1] != '/') l--;
    if (l > 1) l--;
    X.path[l] = 0;
    if (!X.path[0]) { X.path[0] = '/'; X.path[1] = 0; }
}
static int at_root(void) { return X.path[0] == '/' && X.path[1] == 0; }

/* ---------- дані ---------- */
static int lt(int a, int b) {             /* a має стояти перед b; папки завжди зверху */
    if (ents[a].is_dir != ents[b].is_dir) return ents[a].is_dir > ents[b].is_dir;
    int c = 0;
    if (g_sort == SORT_SIZE && !ents[a].is_dir) { c = ents[a].size < ents[b].size ? -1 : ents[a].size > ents[b].size ? 1 : 0; }
    else if (g_sort == SORT_TYPE) { c = ci_cmp(ext_of(ents[a].name), ext_of(ents[b].name)); }
    if (c == 0) c = ci_cmp(ents[a].name, ents[b].name);
    return g_desc ? c > 0 : c < 0;
}

static void sort_entries(void) {
    for (int i = 0; i < X.n; i++) order[i] = (uint16_t)i;
    for (int i = 1; i < X.n; i++) {
        uint16_t v = order[i];
        int j = i - 1;
        while (j >= 0 && lt(v, order[j])) { order[j + 1] = order[j]; j--; }
        order[j + 1] = v;
    }
}

static void refresh_drives(void) {
    int n = usbfs_drive_count();
    if (n > MAX_DRIVES) n = MAX_DRIVES;
    X.dn = 0;
    for (int i = 0; i < n; i++) {
        int d = usbfs_drive_at(i, X.dlabel[X.dn], sizeof X.dlabel[0]);
        if (d < 0) continue;
        X.dnum[X.dn++] = d;
    }
}
static int drive_present(int d) { for (int i = 0; i < X.dn; i++) if (X.dnum[i] == d) return 1; return 0; }

static void load(void) {
    X.n = 0; X.have_space = 0;
    refresh_drives();
    if (X.drive >= 0 && !drive_present(X.drive)) {
        X.drive = -1; X.path[0] = '/'; X.path[1] = 0;
        set_msg("Drive is no longer mounted - switched to RAM disk", 1);
    }
    if (X.drive < 0) {
        FS_FILE *f = fs_get_files();
        int cnt = fs_get_file_count();
        for (int i = 0; i < cnt && X.n < MAXE; i++) {
            usbfs_entry_t *e = &ents[X.n++];
            s_copy(e->name, sizeof e->name, f[i].name);
            e->is_dir = 0;
            e->size = (uint32_t)s_len(f[i].data);
        }
    } else {
        int cnt = 0;
        int rc = usbfs_list(X.drive, X.path, ents, MAXE, &cnt);
        X.n = cnt;
        if (rc) { X.n = 0; fail_msg("Cannot read folder", rc); }
        else if (cnt >= MAXE) set_msg("Folder has more than 256 items - showing the first 256", 1);
        X.have_space = usbfs_drive_space(X.drive, &X.free_kb, &X.total_kb) == 0;
    }
    sort_entries();
    if (X.sel >= X.n) X.sel = X.n - 1;
    if (X.sel < 0) X.sel = 0;
    X.armed = 0;
}

static const usbfs_entry_t *cur_entry(void) {
    if (X.sel < 0 || X.sel >= X.n) return 0;
    return &ents[order[X.sel]];
}

/* ================================================================ розмітка */
static rect_t S_, L_, H_, I_;          /* бічна панель, список, заголовок таблиці, рядок введення */
#define SIDE S_
#define LST  L_

static void lay(void) {
    int by = TB_H + PATH_H, bh = X.ch - by - STAT_H;
    if (bh < 40) bh = 40;
    int sw = g_side == SIDE_HIDDEN ? 0 : SB_W;
    if (sw > X.cw - 120) sw = 0;
    SIDE.y = by; SIDE.h = bh; SIDE.w = sw; SIDE.x = g_side == SIDE_RIGHT ? X.cw - sw : 0;
    int ax = g_side == SIDE_LEFT ? sw : 0, aw = X.cw - sw;
    H_.x = ax; H_.y = by; H_.w = aw; H_.h = g_view == V_DETAILS ? HDR_H : 0;
    I_.x = ax; I_.w = aw; I_.h = X.mode != M_NONE ? INPUT_H : 0; I_.y = by + bh - I_.h;
    LST.x = ax; LST.y = by + H_.h; LST.w = aw - SCR_W; LST.h = bh - H_.h - I_.h;
    if (LST.w < 40) LST.w = 40;
    if (LST.h < 20) LST.h = 20;
}

static int cell_w(void) { return g_view == V_DETAILS ? LST.w : g_view == V_LIST ? 200 : 104; }
static int cell_h(void) { return g_view == V_ICONS ? 98 : 26; }
static int grid_cols(void) { int c = LST.w / cell_w(); return c < 1 ? 1 : c; }
static int vis_rows(void) { int r = LST.h / cell_h(); return r < 1 ? 1 : r; }
static int total_rows(void) { int c = grid_cols(); return (X.n + c - 1) / c; }

static void ensure_visible(void) {
    lay();
    int c = grid_cols(), vr = vis_rows(), row = X.sel / c;
    if (row < X.top) X.top = row;
    if (row >= X.top + vr) X.top = row - vr + 1;
    int mt = total_rows() - vr; if (mt < 0) mt = 0;
    if (X.top > mt) X.top = mt;
    if (X.top < 0) X.top = 0;
}

static void redraw(void) { if (X.win) gui_window_invalidate_client(X.win); }

static int in_rect(int px, int py, const rect_t *r) { return px >= r->x && py >= r->y && px < r->x + r->w && py < r->y + r->h; }

static int btn_w(const char *label) { return CW * s_len(label) + 20; }

static void tb_rect(int i, rect_t *r) {
    int x = 8;
    for (int k = 0; k < i; k++) {
        x += btn_w(btn_label[k]) + 5;
        if (k == B_REFRESH || k == B_DELETE) x += 10;
    }
    r->x = x; r->y = 6; r->w = btn_w(btn_label[i]); r->h = TB_H - 12;
}

static char sort_txt[24];
static struct { rect_t v[V_COUNT], side, sort; int crumb_x, crumb_w; } R2;
static void row2_layout(void) {
    s_copy(sort_txt, sizeof sort_txt, "Sort: ");
    s_cat(sort_txt, sizeof sort_txt, sort_label[g_sort]);
    s_cat(sort_txt, sizeof sort_txt, g_desc ? " v" : " ^");
    int h = PATH_H - 8, y = TB_H + 4, x = X.cw - 8;
    R2.sort.w = btn_w(sort_txt); x -= R2.sort.w; R2.sort.x = x; R2.sort.y = y; R2.sort.h = h; x -= 6;
    R2.side.w = btn_w(side_label[g_side]); x -= R2.side.w; R2.side.x = x; R2.side.y = y; R2.side.h = h; x -= 12;
    for (int i = V_COUNT - 1; i >= 0; i--) {
        R2.v[i].w = btn_w(view_label[i]); x -= R2.v[i].w; R2.v[i].x = x; R2.v[i].y = y; R2.v[i].h = h; x -= 2;
    }
    R2.crumb_x = 10; R2.crumb_w = x - 10;
    if (R2.crumb_w < 40) R2.crumb_w = 40;
}

/* ---------- шлях-«хлібні крихти» ---------- */
typedef struct { char label[48]; int plen; int x, w; } crumb_t;
static crumb_t crumbs[24];
static int ncrumb, crumb_from;

static void build_crumbs(void) {
    ncrumb = 0;
    char pre[24]; drive_prefix(X.drive, pre, sizeof pre);
    s_copy(crumbs[0].label, sizeof crumbs[0].label, pre); crumbs[0].plen = 1; ncrumb = 1;
    int i = 1, l = s_len(X.path);
    while (i < l && ncrumb < 24) {
        int j = i; while (j < l && X.path[j] != '/') j++;
        crumb_t *c = &crumbs[ncrumb++];
        int n = j - i; if (n > 46) n = 46;
        for (int k = 0; k < n; k++) c->label[k] = X.path[i + k];
        c->label[n] = 0; c->plen = j;
        i = j + 1;
    }
    int avail = R2.crumb_w, total = 0;
    crumb_from = 0;
    for (int k = ncrumb - 1; k >= 0; k--) {
        int w = CW * s_len(crumbs[k].label) + (k < ncrumb - 1 ? 3 * CW : 0);
        if (total + w > avail - (k > 0 ? 3 * CW : 0)) { crumb_from = k + 1; break; }
        total += w;
    }
    if (crumb_from >= ncrumb) crumb_from = ncrumb - 1;
    int x = R2.crumb_x + (crumb_from > 0 ? 3 * CW : 0);
    for (int k = crumb_from; k < ncrumb; k++) {
        crumbs[k].x = x; crumbs[k].w = CW * s_len(crumbs[k].label);
        x += crumbs[k].w + 3 * CW;
    }
}

/* ================================================================ іконки */
static void draw_icon(int x, int y, int kind, int s) {
#define PX(dx, dy, w, h, c) gui_draw_rect(x + (dx) * s, y + (dy) * s, (w) * s, (h) * s, (c))
    if (kind == K_FOLDER) {
        PX(0, 2, 7, 3, C_FOLDER_D); PX(0, 4, 16, 11, C_FOLDER_D); PX(0, 6, 16, 9, C_FOLDER); PX(0, 14, 16, 1, C_FOLDER_D);
        return;
    }
    PX(3, 0, 10, 16, C_PAGE_D); PX(3, 1, 10, 14, C_PAGE); PX(10, 1, 3, 3, C_PAGE_D);
    switch (kind) {
    case K_CODE:  PX(5, 5, 3, 1, 0x4FB3A5); PX(5, 7, 6, 1, 0x4FB3A5); PX(7, 9, 4, 1, 0x4FB3A5); PX(5, 11, 5, 1, 0x4FB3A5); break;
    case K_PY:    PX(3, 11, 10, 4, 0xE0B030); PX(5, 5, 4, 2, 0x3E7DB0); PX(7, 7, 4, 2, 0xE0B030); break;
    case K_MRD:   PX(3, 11, 10, 4, 0xB07CD8); PX(5, 5, 6, 1, 0x8A8070); PX(5, 7, 4, 1, 0x8A8070); break;
    case K_HTML:  PX(3, 11, 10, 4, 0xE8883A); PX(5, 5, 6, 1, 0x8A8070); PX(5, 7, 5, 1, 0x8A8070); break;
    case K_IMAGE: PX(4, 4, 8, 8, 0xA9CBE6); PX(4, 9, 8, 3, 0x6DB36D); PX(9, 5, 2, 2, 0xF2C94C); break;
    case K_BIN:   PX(5, 4, 6, 9, 0x6A5A3A); PX(6, 6, 4, 1, C_PAGE); PX(6, 8, 4, 1, C_PAGE); PX(6, 10, 4, 1, C_PAGE); break;
    case K_TEXT:  PX(5, 4, 6, 1, 0x8A8070); PX(5, 6, 6, 1, 0x8A8070); PX(5, 8, 6, 1, 0x8A8070); PX(5, 10, 6, 1, 0x8A8070); PX(5, 12, 4, 1, 0x8A8070); break;
    default:      PX(5, 5, 6, 1, 0x8A8070); PX(5, 7, 6, 1, 0x8A8070); PX(5, 9, 4, 1, 0x8A8070); break;
    }
#undef PX
}

static void draw_drive_icon(int x, int y, int ram) {
    gui_draw_rect(x, y + 4, 16, 9, ram ? 0x8C7B52 : 0x9A9A9A);
    gui_draw_rect(x + 1, y + 5, 14, 3, ram ? 0xB8A46C : 0xC9C9C9);
    gui_draw_rect(x + 11, y + 10, 3, 2, C_OK);
}

static void draw_trunc(int x, int y, int maxch, const char *s, uint32_t col) {
    char b[300];
    int n = 0, l = s_len(s);
    int cut = l > maxch;
    int lim = cut ? maxch - 2 : l;
    if (lim < 0) lim = 0;
    for (int i = 0; i < lim && n < 296; i++) { unsigned char c = (unsigned char)s[i]; b[n++] = cs_printable(c) ? (char)c : '?'; }
    if (cut && maxch >= 2) { b[n++] = '.'; b[n++] = '.'; }
    b[n] = 0;
    gui_draw_text(x, y, b, col);
}

static void draw_btn(int ox, int oy, const rect_t *r, const char *label, int on, int active) {
    uint32_t bg = active ? C_BTN_ON : (on ? C_BTN : C_BTN_OFF);
    uint32_t fg = active ? C_ON_TEXT : (on ? C_TEXT : C_DIM);
    gui_draw_rrect(ox + r->x, oy + r->y, r->w, r->h, bg);
    gui_draw_text(ox + r->x + 10, oy + r->y + (r->h - CH) / 2, label, fg);
}

static int btn_enabled(int i) {
    switch (i) {
    case B_UP:      return !at_root();
    case B_NEWDIR:  return X.drive >= 0;
    case B_RENAME: case B_DELETE: case B_COPY: case B_CUT: return X.n > 0;
    case B_PASTE:   return clip.valid;
    default:        return 1;
    }
}

static int is_cut_item(const usbfs_entry_t *e) {
    return clip.valid && clip.cut && clip.drive == X.drive && s_eq(clip.path, X.path) && s_eq(clip.name, e->name);
}

/* ---------- бічна панель ---------- */
#define SB_ITEM_H 32
static void side_item_rect(int i, rect_t *r) { r->x = SIDE.x + 8; r->y = SIDE.y + 34 + i * SB_ITEM_H; r->w = SIDE.w - 16; r->h = SB_ITEM_H - 4; }
static void scan_rect(rect_t *r) { side_item_rect(X.dn + 1, r); r->y += 6; }

/* ---------- один елемент списку ---------- */
static void paint_item(int ox, int oy, int idx, int x, int y, int w, int h) {
    const usbfs_entry_t *e = &ents[order[idx]];
    int sel = idx == X.sel;
    uint32_t tc = is_cut_item(e) ? C_DIM : (e->is_dir ? 0xF4E4AE : C_TEXT);
    int kind = icon_kind(e);
    x += ox; y += oy;
    if (g_view == V_DETAILS) {
        if (sel) gui_draw_rect(x, y, w, h, X.mode == M_NONE ? C_SEL : C_SEL_DIM);
        else if (idx & 1) gui_draw_rect(x, y, w, h, 0x1B160D);
        draw_icon(x + 10, y + 5, kind, 1);
        int tx = x + w - 200, sx = x + w - 12;
        int name_end = w > 440 ? tx - 10 : sx - 10 - 80;
        draw_trunc(x + 36, y + (h - CH) / 2, (name_end - (x + 36)) / CW, e->name, tc);
        if (w > 440) { char t[16]; type_text(e, t, sizeof t); gui_draw_text(tx, y + (h - CH) / 2, t, C_DIM); }
        if (e->is_dir) gui_draw_text(sx - CW * 5, y + (h - CH) / 2, "<DIR>", C_DIM);
        else { char sz[16]; size_text(e->size, sz); gui_draw_text(sx - CW * s_len(sz), y + (h - CH) / 2, sz, C_DIM); }
    } else if (g_view == V_LIST) {
        if (sel) gui_draw_rrect(x + 2, y + 1, w - 4, h - 2, X.mode == M_NONE ? C_SEL : C_SEL_DIM);
        draw_icon(x + 10, y + 5, kind, 1);
        draw_trunc(x + 34, y + (h - CH) / 2, (w - 42) / CW, e->name, tc);
    } else {
        if (sel) gui_draw_rrect(x + 3, y + 2, w - 6, h - 4, X.mode == M_NONE ? C_SEL : C_SEL_DIM);
        draw_icon(x + (w - 48) / 2, y + 8, kind, 3);
        int maxch = (w - 8) / CW, l = s_len(e->name);
        int shown = l > maxch ? maxch : l;
        draw_trunc(x + (w - shown * CW) / 2, y + 62, maxch, e->name, tc);
        if (!e->is_dir) { char sz[16]; size_text(e->size, sz); gui_draw_text(x + (w - CW * s_len(sz)) / 2, y + 78, sz, C_DIM); }
    }
}

static void paint_cb(gui_window_t *win, int cx, int cy, int cw, int ch, void *ctx) {
    (void)win; (void)ctx;
    X.cw = cw; X.ch = ch;
    ensure_visible();
    row2_layout();
    build_crumbs();
    int ox = cx, oy = cy;

    gui_draw_rect(ox, oy, cw, ch, C_BG);

    /* --- тулбар --- */
    gui_draw_rect(ox, oy, cw, TB_H, C_PANEL);
    gui_draw_rect(ox, oy + TB_H - 1, cw, 1, C_LINE);
    for (int i = 0; i < B_COUNT; i++) {
        rect_t r; tb_rect(i, &r);
        if (r.x + r.w > cw - 4) break;
        draw_btn(ox, oy, &r, btn_label[i], btn_enabled(i), 0);
    }

    /* --- адресний рядок + перемикачі вигляду --- */
    gui_draw_rect(ox, oy + TB_H, cw, PATH_H, C_BAR);
    gui_draw_rect(ox, oy + TB_H + PATH_H - 1, cw, 1, C_LINE);
    {
        int ty = oy + TB_H + (PATH_H - CH) / 2;
        if (crumb_from > 0) gui_draw_text(ox + R2.crumb_x, ty, "..", C_DIM);
        for (int k = crumb_from; k < ncrumb; k++) {
            int last = k == ncrumb - 1;
            gui_draw_text(ox + crumbs[k].x, ty, crumbs[k].label, last ? C_ACCENT : C_TEXT);
            if (!last) gui_draw_text(ox + crumbs[k].x + crumbs[k].w + CW, ty, ">", C_DIM);
        }
        for (int i = 0; i < V_COUNT; i++) draw_btn(ox, oy, &R2.v[i], view_label[i], 1, g_view == i);
        draw_btn(ox, oy, &R2.side, side_label[g_side], 1, 0);
        draw_btn(ox, oy, &R2.sort, sort_txt, 1, 0);
    }

    /* --- бічна панель --- */
    if (SIDE.w > 0) {
        gui_draw_rect(ox + SIDE.x, oy + SIDE.y, SIDE.w, SIDE.h, C_PANEL);
        gui_draw_rect(ox + (g_side == SIDE_LEFT ? SIDE.x + SIDE.w - 1 : SIDE.x), oy + SIDE.y, 1, SIDE.h, C_LINE);
        gui_draw_text(ox + SIDE.x + 14, oy + SIDE.y + 8, "PLACES", C_DIM);
        for (int i = 0; i <= X.dn; i++) {
            rect_t r; side_item_rect(i, &r);
            int drv = i == 0 ? -1 : X.dnum[i - 1];
            if (drv == X.drive) gui_draw_rrect(ox + r.x, oy + r.y, r.w, r.h, C_SEL);
            draw_drive_icon(ox + r.x + 8, oy + r.y + (r.h - 16) / 2, i == 0);
            char t[40]; t[0] = 0;
            if (i == 0) s_copy(t, sizeof t, "RAM disk");
            else { drive_prefix(drv, t, sizeof t); s_cat(t, sizeof t, " "); s_cat(t, sizeof t, X.dlabel[i - 1]); }
            draw_trunc(ox + r.x + 32, oy + r.y + (r.h - CH) / 2, (r.w - 38) / CW, t, C_TEXT);
        }
        {
            rect_t r; scan_rect(&r);
            gui_draw_rrect(ox + r.x, oy + r.y, r.w, r.h, C_BTN);
            gui_draw_text(ox + r.x + 32, oy + r.y + (r.h - CH) / 2, "Scan USB", C_TEXT);
        }
        int yy = SIDE.y + 34 + (X.dn + 2) * SB_ITEM_H + 14;
        if (X.have_space && X.total_kb) {
            int bw = SIDE.w - 28;
            uint32_t used = X.total_kb - X.free_kb;
            uint32_t uu = used, tt = X.total_kb;
            while (tt > 0xFFFFFu) { uu >>= 1; tt >>= 1; }
            int fill = tt ? (int)(uu * (uint32_t)bw / tt) : 0; if (fill < 0) fill = 0; if (fill > bw) fill = bw;
            gui_draw_text(ox + SIDE.x + 14, oy + yy, "Space", C_DIM);
            gui_draw_rrect(ox + SIDE.x + 14, oy + yy + 22, bw, 8, C_LINE);
            if (fill > 2) gui_draw_rrect(ox + SIDE.x + 14, oy + yy + 22, fill, 8, C_ACCENT);
            char a[16], b[16], t[48]; kb_text(X.free_kb, a); kb_text(X.total_kb, b);
            t[0] = 0; s_cat(t, sizeof t, a); s_cat(t, sizeof t, " free of "); s_cat(t, sizeof t, b);
            draw_trunc(ox + SIDE.x + 14, oy + yy + 36, (SIDE.w - 20) / CW, t, C_DIM);
            yy += 66;
        }
        if (clip.valid && yy + 44 < SIDE.y + SIDE.h) {
            gui_draw_text(ox + SIDE.x + 14, oy + yy, clip.cut ? "Clipboard (cut)" : "Clipboard (copy)", C_DIM);
            draw_trunc(ox + SIDE.x + 14, oy + yy + 22, (SIDE.w - 20) / CW, clip.name, C_ACCENT);
        }
    }

    /* --- заголовок таблиці --- */
    if (H_.h) {
        int hx = ox + H_.x, hy = oy + H_.y;
        gui_draw_rect(hx, hy, H_.w, HDR_H, C_BAR);
        gui_draw_rect(hx, hy + HDR_H - 1, H_.w, 1, C_LINE);
        const char *ar = g_desc ? " v" : " ^";
        char nm[16]; s_copy(nm, sizeof nm, "Name"); if (g_sort == SORT_NAME) s_cat(nm, sizeof nm, ar);
        char ty[16]; s_copy(ty, sizeof ty, "Type"); if (g_sort == SORT_TYPE) s_cat(ty, sizeof ty, ar);
        char sz[16]; s_copy(sz, sizeof sz, "Size"); if (g_sort == SORT_SIZE) s_cat(sz, sizeof sz, ar);
        gui_draw_text(hx + 36, hy + (HDR_H - CH) / 2, nm, g_sort == SORT_NAME ? C_ACCENT : C_DIM);
        if (H_.w > 440) gui_draw_text(hx + H_.w - 200, hy + (HDR_H - CH) / 2, ty, g_sort == SORT_TYPE ? C_ACCENT : C_DIM);
        gui_draw_text(hx + H_.w - 12 - CW * s_len(sz), hy + (HDR_H - CH) / 2, sz, g_sort == SORT_SIZE ? C_ACCENT : C_DIM);
    }

    /* --- елементи --- */
    {
        int c = grid_cols(), vr = vis_rows(), cwid = cell_w(), chei = cell_h();
        for (int r = 0; r < vr; r++) {
            for (int k = 0; k < c; k++) {
                int idx = (X.top + r) * c + k;
                if (idx >= X.n) break;
                paint_item(ox, oy, idx, LST.x + k * cwid, LST.y + r * chei, cwid, chei);
            }
        }
        if (X.n == 0) gui_draw_text(ox + LST.x + 30, oy + LST.y + 14, X.drive < 0 ? "(no files - press Ctrl+N to create one)" : "(empty folder)", C_DIM);
        int tr = total_rows();
        gui_draw_rect(ox + LST.x + LST.w, oy + LST.y, SCR_W, LST.h, C_PANEL);
        if (tr > vr) {
            int track = LST.h, bar = track * vr / tr; if (bar < 20) bar = 20;
            int span = track - bar, mt = tr - vr;
            int by = mt > 0 ? span * X.top / mt : 0;
            gui_draw_rrect(ox + LST.x + LST.w + 2, oy + LST.y + by, SCR_W - 4, bar, C_SEL);
        }
    }

    /* --- рядок введення імені --- */
    if (I_.h) {
        gui_draw_rect(ox + I_.x, oy + I_.y, I_.w, I_.h, C_BAR);
        gui_draw_rect(ox + I_.x, oy + I_.y, I_.w, 1, C_ACCENT);
        const char *lab = X.mode == M_NEW_DIR ? "New folder:" : X.mode == M_NEW_FILE ? "New file:" : "Rename to:";
        gui_draw_text(ox + I_.x + 12, oy + I_.y + (I_.h - CH) / 2, lab, C_ACCENT);
        int bx = I_.x + 12 + CW * (s_len(lab) + 1), bw = I_.w - (bx - I_.x) - 150;
        if (bw > 60) {
            gui_draw_rrect(ox + bx, oy + I_.y + 5, bw, I_.h - 10, C_BG);
            char t[110]; s_copy(t, sizeof t, X.nbuf); s_cat(t, sizeof t, "_");
            int mc = (bw - 12) / CW, l = s_len(t);
            draw_trunc(ox + bx + 6, oy + I_.y + (I_.h - CH) / 2, mc, l > mc ? t + (l - mc) : t, C_TEXT);
        }
        gui_draw_text(ox + I_.x + I_.w - 140, oy + I_.y + (I_.h - CH) / 2, "Enter / Esc", C_DIM);
    }

    /* --- рядок стану --- */
    {
        int sy = oy + ch - STAT_H;
        gui_draw_rect(ox, sy, cw, STAT_H, C_PANEL);
        gui_draw_rect(ox, sy, cw, 1, C_LINE);
        int maxch = (cw - 24) / CW;
        char t[200]; t[0] = 0;
        uint32_t col = C_DIM;
        if (X.msg[0]) { s_copy(t, sizeof t, X.msg); col = X.msg_err ? C_ERR : C_OK; }
        else {
            put_u(t, sizeof t, (uint32_t)X.n); s_cat(t, sizeof t, X.n == 1 ? " item" : " items");
            const usbfs_entry_t *e = cur_entry();
            if (e) {
                char ty[16], sz[16];
                type_text(e, ty, sizeof ty);
                s_cat(t, sizeof t, "   |   "); s_cat(t, sizeof t, e->name);
                s_cat(t, sizeof t, "  -  "); s_cat(t, sizeof t, ty);
                if (!e->is_dir) { size_text(e->size, sz); s_cat(t, sizeof t, ", "); s_cat(t, sizeof t, sz); }
            }
        }
        draw_trunc(ox + 12, sy + (STAT_H - CH) / 2, maxch, t, col);
        {
            const char *hint = "Ctrl+C/X/V  Ctrl+L view  Ctrl+B side  Ctrl+S sort";
            int hw = CW * s_len(hint);
            if (!X.msg[0] && 12 + CW * s_len(t) + 24 + hw + 12 < cw)
                gui_draw_text(ox + cw - 12 - hw, sy + (STAT_H - CH) / 2, hint, 0x6E6450);
        }
    }
}

/* ================================================================ дії */
static void select_name(const char *name) {
    for (int i = 0; i < X.n; i++) if (s_eq(ents[order[i]].name, name)) { X.sel = i; ensure_visible(); return; }
}

static void apply_sort(void) {
    char keep[256]; const usbfs_entry_t *e = cur_entry();
    s_copy(keep, sizeof keep, e ? e->name : "");
    sort_entries();
    if (keep[0]) select_name(keep);
    ensure_visible();
    redraw();
}

static void go_drive(int drive) {
    X.drive = drive; X.path[0] = '/'; X.path[1] = 0;
    X.sel = X.top = 0; X.mode = M_NONE; clear_msg();
    load();
    redraw();
}

static void go_path_len(int plen) {            /* перейти до префікса поточного шляху */
    if (plen < 1) plen = 1;
    if (plen >= s_len(X.path)) return;
    if (plen == 1) { X.path[0] = '/'; X.path[1] = 0; } else X.path[plen] = 0;
    X.sel = X.top = 0; X.mode = M_NONE; clear_msg();
    load(); redraw();
}

static void act_up(void) {
    if (at_root()) return;
    char from[64];
    int l = s_len(X.path), k = l;
    while (k > 0 && X.path[k - 1] != '/') k--;
    s_copy(from, sizeof from, X.path + k);
    path_up();
    X.sel = X.top = 0; clear_msg();
    load();
    select_name(from);
    redraw();
}

static void act_open(void) {
    const usbfs_entry_t *e = cur_entry();
    if (!e) return;
    clear_msg();
    if (e->is_dir) {
        char p[PATH_MAX_];
        join(p, sizeof p, X.path, e->name);
        if (s_len(p) >= PATH_MAX_ - 2) { set_msg("Path too long", 1); redraw(); return; }
        s_copy(X.path, sizeof X.path, p);
        X.sel = X.top = 0;
        load();
    } else {
        char name[PATH_MAX_ + 16];
        full_path(name, sizeof name, X.drive, X.path, e->name);
        if (X.drive >= 0 && ends_ci(e->name, ".png")) {
            if (!gui_image_open(name)) set_msg("Cannot open image viewer (too many windows?)", 1);
        } else if (X.drive >= 0 && (ends_ci(e->name, ".html") || ends_ci(e->name, ".htm"))) {
            if (!gui_browser_open(name)) set_msg("Cannot open browser (too many windows?)", 1);
        } else if (!gui_editor_open(name)) {
            set_msg("Cannot open editor (too many windows?)", 1);
        }
    }
    ensure_visible();
    redraw();
}

static void act_delete(void) {
    const usbfs_entry_t *e = cur_entry();
    if (!e) return;
    if (X.armed != X.sel + 1) {
        char m[112];
        s_copy(m, sizeof m, "Press Delete again to remove '");
        s_cat(m, sizeof m, e->name);
        s_cat(m, sizeof m, "'");
        set_msg(m, 1);
        X.armed = X.sel + 1;
        redraw();
        return;
    }
    char name[256]; s_copy(name, sizeof name, e->name);
    int rc;
    if (X.drive < 0) rc = fs_delete(name) ? -2 : 0;
    else { char p[PATH_MAX_]; join(p, sizeof p, X.path, name); rc = usbfs_remove(X.drive, p); }
    int keep = X.sel;
    X.armed = 0;
    if (rc) {
        if (rc == -7) set_msg("Folder is not empty", 1); else fail_msg("Delete failed", rc);
        redraw();
        return;
    }
    load();
    X.sel = keep; if (X.sel >= X.n) X.sel = X.n - 1; if (X.sel < 0) X.sel = 0;
    ensure_visible();
    set_msg("Deleted", 0);
    redraw();
}

static void begin_name(int mode) {
    const usbfs_entry_t *e = cur_entry();
    if (mode == M_RENAME && !e) return;
    if (X.drive < 0 && mode == M_NEW_DIR) { set_msg("RAM disk has no folders", 1); redraw(); return; }
    if (X.drive < 0 && mode == M_RENAME && e->is_dir) return;
    X.mode = mode; X.armed = 0; clear_msg();
    X.nlen = 0; X.nbuf[0] = 0;
    if (mode == M_RENAME) { s_copy(X.nbuf, sizeof X.nbuf, e->name); X.nlen = s_len(X.nbuf); }
    ensure_visible();
    redraw();
}

static int name_char_ok(int c) {
    if (c < 0 || c > 255 || !cs_printable(c)) return 0;
    switch (c) { case '/': case '\\': case ':': case '*': case '?': case '"': case '<': case '>': case '|': return 0; }
    return 1;
}

static void commit_name(void) {
    if (X.nlen == 0) { X.mode = M_NONE; ensure_visible(); redraw(); return; }
    int rc = 0;
    char name[100]; s_copy(name, sizeof name, X.nbuf);
    if (X.drive < 0) {
        if (X.mode == M_NEW_FILE) { int r = fs_new_file(name); rc = r == 0 ? 0 : (r == -1 ? -3 : r == -2 ? -6 : -8); }
        else {
            const usbfs_entry_t *e = cur_entry();
            char old[256]; s_copy(old, sizeof old, e ? e->name : "");
            int r = fs_rename_file(old, name); rc = r == 0 ? 0 : (r == -2 ? -3 : r == -1 ? -2 : -8);
        }
    } else {
        char p[PATH_MAX_]; join(p, sizeof p, X.path, name);
        if (X.mode == M_RENAME) {
            const usbfs_entry_t *e = cur_entry();
            char o[PATH_MAX_]; join(o, sizeof o, X.path, e ? e->name : "");
            rc = usbfs_rename(X.drive, o, p);
        } else rc = usbfs_make(X.drive, p, X.mode == M_NEW_DIR);
    }
    if (rc) {
        fail_msg(rc == -3 ? "Name already exists" : "Failed", rc);
        if (rc == -3) set_msg("Name already exists", 1);
        redraw();
        return;
    }
    X.mode = M_NONE;
    load();
    select_name(name);
    set_msg("Done", 0);
    ensure_visible();
    redraw();
}

static void act_refresh(void) { clear_msg(); load(); ensure_visible(); redraw(); }

static void act_scan(void) {
    set_msg("Scanning USB...", 0);
    int n = usbfs_rescan();
    refresh_drives();
    load();
    if (n == 0) set_msg("No USB flash drive with FAT32/exFAT found", 1); else set_msg("USB drives updated", 0);
    redraw();
}

/* ---------- вигляд ---------- */
static void cycle_view(void) { g_view = (g_view + 1) % V_COUNT; X.top = 0; ensure_visible(); redraw(); }
static void set_view(int v) { g_view = v; X.top = 0; ensure_visible(); redraw(); }
static void cycle_side(void) { g_side = (g_side + 1) % SIDE_COUNT; ensure_visible(); redraw(); }
static void cycle_sort(void) {
    if (g_desc) { g_desc = 0; g_sort = (g_sort + 1) % SORT_COUNT; } else g_desc = 1;
    if (!g_desc && g_sort == SORT_NAME) { /* повний круг — знову за назвою, за зростанням */ }
    apply_sort();
}
static void sort_by(int s) {
    if (g_sort == s) g_desc = !g_desc; else { g_sort = s; g_desc = 0; }
    apply_sort();
}

/* ---------- буфер обміну ---------- */
static int name_exists(const char *n) { for (int i = 0; i < X.n; i++) if (s_eq(ents[i].name, n)) return 1; return 0; }

static void unique_name(const char *base, char *out, int sz) {
    s_copy(out, sz, base);
    if (!name_exists(out)) return;
    char stem[200], ext[40];
    int l = s_len(base), dot = -1;
    for (int i = l - 1; i > 0; i--) if (base[i] == '.') { dot = i; break; }
    if (dot < 0) { s_copy(stem, sizeof stem, base); ext[0] = 0; }
    else { for (int i = 0; i < dot && i < 198; i++) { stem[i] = base[i]; stem[i + 1] = 0; } s_copy(ext, sizeof ext, base + dot); }
    for (int n = 1; n < 100; n++) {
        s_copy(out, sz, stem);
        s_cat(out, sz, n == 1 ? " (copy)" : " (copy ");
        if (n > 1) { put_u(out, sz, (uint32_t)n); s_cat(out, sz, ")"); }
        s_cat(out, sz, ext);
        if (!name_exists(out)) return;
    }
}

static void act_copy(int cut) {
    const usbfs_entry_t *e = cur_entry();
    if (!e) return;
    clip.valid = 1; clip.cut = cut; clip.drive = X.drive; clip.is_dir = e->is_dir; clip.size = e->size;
    s_copy(clip.path, sizeof clip.path, X.path);
    s_copy(clip.name, sizeof clip.name, e->name);
    char m[112]; s_copy(m, sizeof m, cut ? "Cut '" : "Copied '"); s_cat(m, sizeof m, e->name);
    s_cat(m, sizeof m, cut ? "' - open the target folder and press Paste" : "'");
    set_msg(m, 0);
    redraw();
}

static const char *paste_error(int rc) {
    switch (rc) {
    case -100: return "File is too large (limit 8 MB)";
    case -101: return "Not enough memory";
    case -102: return "RAM disk files are limited to 1 KB";
    case -103: return "Name is too long for the RAM disk";
    default:   return 0;
    }
}

static void act_paste(void) {
    if (!clip.valid) return;
    char dst[256];
    int same_dir = clip.drive == X.drive && s_eq(clip.path, X.path);
    if (clip.cut && same_dir) { set_msg("Already in this folder", 1); redraw(); return; }
    if (clip.is_dir) {
        if (!clip.cut || clip.drive < 0 || clip.drive != X.drive) { set_msg("Copying folders is not supported yet (folders can only be moved on the same drive)", 1); redraw(); return; }
    }
    unique_name(clip.name, dst, sizeof dst);
    int rc = 0;

    /* швидкий шлях: переміщення в межах одного диска */
    if (clip.cut && clip.drive >= 0 && clip.drive == X.drive) {
        char from[PATH_MAX_], to[PATH_MAX_];
        join(from, sizeof from, clip.path, clip.name);
        join(to, sizeof to, X.path, dst);
        rc = usbfs_rename(X.drive, from, to);
        if (rc == 0) goto done;
        if (clip.is_dir) { fail_msg("Move failed", rc); redraw(); return; }
    }

    {   /* копіювання: читаємо весь файл, пишемо у цільову папку */
        char *buf = 0; uint32_t len = 0; int own = 0;
        if (clip.drive < 0) {
            const char *d = fs_read(clip.name);
            if (!d) { set_msg("Source file no longer exists", 1); redraw(); return; }
            buf = (char *)d; len = (uint32_t)s_len(d);
        } else {
            if (clip.size > COPY_MAX) rc = -100;
            else {
                buf = (char *)kmalloc((size_t)clip.size + 1);
                if (!buf) rc = -101;
                else {
                    own = 1;
                    char p[PATH_MAX_ + 16]; full_path(p, sizeof p, clip.drive, clip.path, clip.name);
                    rc = usbfs_read(p, buf, clip.size + 1, &len);
                    if (!rc) buf[len] = 0;
                }
            }
        }
        if (!rc) {
            if (X.drive < 0) {
                if (len > 1023) rc = -102;
                else if (s_len(dst) > 62) rc = -103;
                else {
                    int r = fs_new_file(dst);
                    if (r != 0) rc = r == -1 ? -3 : -8;
                    else {
                        FS_FILE *f = fs_find(dst);
                        if (!f) rc = -8;
                        else { for (uint32_t i = 0; i < len; i++) f->data[i] = buf[i]; f->data[len] = 0; f->size = len; }
                    }
                }
            } else {
                char p[PATH_MAX_ + 16]; full_path(p, sizeof p, X.drive, X.path, dst);
                rc = usbfs_write(p, buf, len);
            }
        }
        if (own && buf) kfree(buf);
        if (rc) {
            const char *pm = paste_error(rc);
            if (pm) set_msg(pm, 1); else fail_msg("Paste failed", rc);
            redraw();
            return;
        }
        if (clip.cut) {       /* вирізання = копія + видалення оригіналу */
            int r2;
            if (clip.drive < 0) r2 = fs_delete(clip.name) ? -2 : 0;
            else { char from[PATH_MAX_]; join(from, sizeof from, clip.path, clip.name); r2 = usbfs_remove(clip.drive, from); }
            if (r2) set_msg("Pasted, but the original could not be removed", 1);
        }
    }
done:
    if (clip.cut) clip.valid = 0;
    load();
    select_name(dst);
    {
        char m[112]; s_copy(m, sizeof m, clip.valid ? "Pasted '" : "Moved '"); s_cat(m, sizeof m, dst); s_cat(m, sizeof m, "'");
        if (!X.msg[0] || !X.msg_err) set_msg(m, 0);
    }
    ensure_visible();
    redraw();
}

/* ================================================================ події */
static void on_resize(gui_window_t *w, int cw, int ch, void *ctx) {
    (void)w; (void)ctx;
    X.cw = cw; X.ch = ch;
    ensure_visible();
}

static void move_sel(int to) {
    if (X.n == 0) return;
    if (to < 0) to = 0;
    if (to >= X.n) to = X.n - 1;
    if (to != X.sel) { X.sel = to; X.armed = 0; clear_msg(); }
    ensure_visible();
    redraw();
}

static void toolbar_action(int i) {
    if (X.mode != M_NONE) { X.mode = M_NONE; clear_msg(); }
    switch (i) {
    case B_UP:      act_up(); break;
    case B_REFRESH: act_refresh(); break;
    case B_NEWDIR:  begin_name(M_NEW_DIR); break;
    case B_NEWFILE: begin_name(M_NEW_FILE); break;
    case B_RENAME:  begin_name(M_RENAME); break;
    case B_DELETE:  act_delete(); break;
    case B_COPY:    act_copy(0); break;
    case B_CUT:     act_copy(1); break;
    case B_PASTE:   act_paste(); break;
    }
}

static void scroll_to_y(int y) {
    int tr = total_rows(), vr = vis_rows(), mt = tr - vr;
    if (mt <= 0) return;
    int rel = y - LST.y; if (rel < 0) rel = 0; if (rel > LST.h) rel = LST.h;
    int nt = mt * rel / LST.h;
    if (nt != X.top) { X.top = nt; redraw(); }
}

static void on_click(gui_window_t *w, int x, int y, void *ctx) {
    (void)w; (void)ctx;
    lay(); row2_layout(); build_crumbs();
    X.sb_drag = 0;

    if (y < TB_H) {
        for (int i = 0; i < B_COUNT; i++) {
            rect_t r; tb_rect(i, &r);
            if (r.x + r.w > X.cw - 4) break;
            if (!in_rect(x, y, &r)) continue;
            if (btn_enabled(i)) toolbar_action(i);
            return;
        }
        return;
    }

    if (y < TB_H + PATH_H) {
        for (int i = 0; i < V_COUNT; i++) if (in_rect(x, y, &R2.v[i])) { set_view(i); return; }
        if (in_rect(x, y, &R2.side)) { cycle_side(); return; }
        if (in_rect(x, y, &R2.sort)) { cycle_sort(); return; }
        for (int k = crumb_from; k < ncrumb; k++)
            if (x >= crumbs[k].x - 4 && x < crumbs[k].x + crumbs[k].w + 4 && k < ncrumb - 1) { go_path_len(crumbs[k].plen); return; }
        return;
    }

    if (SIDE.w > 0 && in_rect(x, y, &SIDE)) {
        for (int i = 0; i <= X.dn; i++) {
            rect_t r; side_item_rect(i, &r);
            if (in_rect(x, y, &r)) { go_drive(i == 0 ? -1 : X.dnum[i - 1]); return; }
        }
        rect_t r; scan_rect(&r);
        if (in_rect(x, y, &r)) act_scan();
        return;
    }

    if (H_.h && in_rect(x, y, &H_)) {
        int rx = x - H_.x;
        if (rx > H_.w - 110) sort_by(SORT_SIZE);
        else if (H_.w > 440 && rx > H_.w - 210) sort_by(SORT_TYPE);
        else sort_by(SORT_NAME);
        return;
    }

    if (x >= LST.x + LST.w && x < LST.x + LST.w + SCR_W && y >= LST.y && y < LST.y + LST.h) {
        X.sb_drag = 1; scroll_to_y(y); return;
    }

    if (in_rect(x, y, &LST)) {
        int c = grid_cols(), col = (x - LST.x) / cell_w(), row = (y - LST.y) / cell_h();
        if (col >= c || row >= vis_rows()) return;
        int idx = (X.top + row) * c + col;
        if (idx >= X.n) return;
        if (X.mode != M_NONE) { X.mode = M_NONE; clear_msg(); ensure_visible(); }
        uint32_t now = klog_uptime_ms();
        int dbl = (idx == X.last_row) && (now - X.last_ms < DBL_MS) && idx == X.sel;
        X.last_ms = now; X.last_row = idx;
        if (idx != X.sel) { X.sel = idx; X.armed = 0; clear_msg(); }
        if (dbl) { X.last_row = -1; act_open(); return; }
        redraw();
    }
}

static void on_drag(gui_window_t *w, int x, int y, void *ctx) { (void)w; (void)x; (void)ctx; if (X.sb_drag) scroll_to_y(y); }
static void on_release(gui_window_t *w, int x, int y, void *ctx) { (void)w; (void)x; (void)y; (void)ctx; X.sb_drag = 0; }

static void on_wheel(gui_window_t *w, int delta, void *ctx) {
    (void)w; (void)ctx;
    lay();
    int vr = vis_rows(), mt = total_rows() - vr; if (mt < 0) mt = 0;
    int step = g_view == V_ICONS ? 1 : 3;
    int nt = X.top - delta * step;
    if (nt > mt) nt = mt;
    if (nt < 0) nt = 0;
    if (nt != X.top) { X.top = nt; redraw(); }
}

static void type_ahead(int ch) {
    uint32_t now = klog_uptime_ms();
    if (now - X.ta_ms > 900) X.ta_len = 0;
    X.ta_ms = now;
    if (X.ta_len < (int)sizeof X.ta - 1) { X.ta[X.ta_len++] = (char)ch; X.ta[X.ta_len] = 0; }
    for (int i = 0; i < X.n; i++) {
        const char *nm = ents[order[i]].name; int ok = 1;
        for (int k = 0; k < X.ta_len; k++) if (!nm[k] || lower(nm[k]) != lower(X.ta[k])) { ok = 0; break; }
        if (ok) { move_sel(i); return; }
    }
}

static void on_key(gui_window_t *w, const gui_key_t *k, void *ctx) {
    (void)w; (void)ctx;
    lay();

    if (X.mode != M_NONE) {                                   /* введення імені */
        if (k->code == GUI_KEY_ESC) { X.mode = M_NONE; clear_msg(); ensure_visible(); redraw(); return; }
        if (k->code == GUI_KEY_ENTER) { commit_name(); return; }
        if (k->code == GUI_KEY_BACKSPACE) { if (X.nlen > 0) X.nbuf[--X.nlen] = 0; clear_msg(); redraw(); return; }
        if (!k->ctrl && !k->alt && name_char_ok(k->code) && X.nlen < 96) { X.nbuf[X.nlen++] = (char)k->code; X.nbuf[X.nlen] = 0; clear_msg(); redraw(); }
        return;
    }

    if (k->ctrl) {
        switch (k->code) {
        case 'c': case 'C': act_copy(0); return;
        case 'x': case 'X': act_copy(1); return;
        case 'v': case 'V': act_paste(); return;
        case 'n': case 'N': begin_name(M_NEW_FILE); return;
        case 'd': case 'D': begin_name(M_NEW_DIR); return;
        case 'r': case 'R': begin_name(M_RENAME); return;
        case 'l': case 'L': cycle_view(); return;
        case 'b': case 'B': cycle_side(); return;
        case 's': case 'S': cycle_sort(); return;
        default: break;
        }
    }

    int c = grid_cols(), rows = vis_rows();
    switch (k->code) {
    case GUI_KEY_UP:    move_sel(X.sel - c); break;
    case GUI_KEY_DOWN:  move_sel(X.sel + c); break;
    case GUI_KEY_PGUP:  move_sel(X.sel - rows * c); break;
    case GUI_KEY_PGDN:  move_sel(X.sel + rows * c); break;
    case GUI_KEY_HOME:  move_sel(0); break;
    case GUI_KEY_END:   move_sel(X.n - 1); break;
    case GUI_KEY_ENTER: act_open(); break;
    case GUI_KEY_BACKSPACE: act_up(); break;
    case GUI_KEY_DELETE:    act_delete(); break;
    case GUI_KEY_ESC:   X.ta_len = 0; clear_msg(); redraw(); break;
    case GUI_KEY_LEFT:  if (c > 1) move_sel(X.sel - 1); else act_up(); break;
    case GUI_KEY_RIGHT: if (c > 1) move_sel(X.sel + 1); else { const usbfs_entry_t *e = cur_entry(); if (e && e->is_dir) act_open(); } break;
    default:
        if (!k->ctrl && !k->alt && k->code >= 32 && k->code < 256 && name_char_ok(k->code)) type_ahead(k->code);
        break;
    }
}

static void on_close(gui_window_t *w, void *ctx) {
    (void)w; (void)ctx;
    X.win = 0;
}

static const gui_ops_t ex_ops = {
    .paint = paint_cb, .resize = on_resize, .key = on_key, .click = on_click,
    .wheel = on_wheel, .close = on_close, .can_close = 0, .drag = on_drag, .release = on_release,
};

gui_window_t *gui_explorer_open(void) {
    if (X.win) { gui_window_focus(X.win); return X.win; }

    X.drive = -1;
    X.path[0] = '/'; X.path[1] = 0;
    X.n = X.sel = X.top = 0;
    X.mode = M_NONE; X.nlen = 0; X.nbuf[0] = 0; X.armed = 0; X.sb_drag = 0; X.ta_len = 0;
    X.last_ms = 0; X.last_row = -1;
    clear_msg();

    gui_window_t *win = gui_window_create(100, 56, 860, 540, "Explorer");
    if (!win) return 0;
    X.win = win;
    gui_window_set_icon(win, GUI_ICON_FOLDER);
    gui_window_set_resizable(win, 1);
    X.cw = 860; X.ch = 540 - GUI_TITLE_H;
    gui_window_set_ops(win, &ex_ops, 0);

    load();
    if (X.dn > 0) { X.drive = X.dnum[0]; load(); }          /* флешка вже змонтована — відкриваємо її */
    ensure_visible();
    gui_window_focus(win);
    return win;
}