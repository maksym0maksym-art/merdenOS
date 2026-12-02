/*
 * MerdenOS Setup — інсталятор у стилі x16-PRos: синій екран, подвійні рамки,
 * список "Available options" зліва і "Selected" справа.
 *
 * Порядок екранів:
 *    1. Install MerdenOS / Try MerdenOS (Live)   — що робити;
 *    2. імʼя користувача і комп'ютера;
 *    3. стиль промта (з превʼю);
 *    4. (лише Install) вибір диска — [hdN] IDE і [usbN] USB-флешки, без пункту Live:
 *       Enter -> підтвердження стирання -> справжнє встановлення (installer.c):
 *       MBR + FAT32 + kernel.bin + GRUB для BIOS і UEFI. Носій, з якого завантажились, недоступний.
 *    Для Live після кроку 3 нічого не пишемо на диск, а завантажуємось далі (нік і промт діють).
 *    Esc на кроці 1 пропускає Setup (Live зі значеннями за замовчуванням); на кроках 3-4 — назад.
 *  - Екран показується лише якщо GRUB дав ядру власний kernel.bin модулем (live-носій);
 *    у встановленій системі його нема, і вона вантажиться одразу.
 *
 * Екран — віртуальна сітка 80x25 клітинок по 8x18 (шрифт font8x18), яка масштабується
 * цілим коефіцієнтом і центрується, тож виглядає однаково на 1024x768 і на 1920x1080.
 * Рамки, патерни ░▒▓ та піктограма диска малюються прямокутниками (у CP1251 їх нема).
 * Тільки ASCII-рядки: Makefile збирає з -fexec-charset=CP1251.
 */
#include <stdint.h>
#include "setup.h"
#include "../../kernel/headers/framebuffer.h"
#include "../../kernel/headers/keyboard.h"     /* inb() */
#include "../../kernel/headers/mouse.h"        /* ps2_mouse_feed() */
#include "../../kernel/headers/IDE_drive.h"
#include "../../kernel/headers/usb_msc.h"
#include "../../kernel/headers/bootmod.h"
#include "../../kernel/headers/acpi.h"            /* acpi_reboot() */
#include "installer.h"
#include "../../kernel/fonts/fonts.h"          /* font8x18 */
#include "merden_cfg.h"


/* ---------- палітра (як у PRos) ---------- */
#define COL_BG      0x0000AA
#define COL_FG      0xFFFFFF
#define COL_DIM     0xAAAAAA
#define COL_GREEN   0x55FF55
#define COL_RED     0xFF5555
#define COL_BLACK   0x000000
#define COL_SHADE   0x5555FF      /* світліший синій для патерну */

#define GCOLS 80
#define GROWS 25
#define CW 8
#define CH 18
#define VW (GCOLS * CW)           /* 640 */
#define VH (GROWS * CH)           /* 450 */

static uint32_t S, OX, OY;        /* масштаб та зсув (центрування) */

/* ---------- примітиви у віртуальних пікселях ---------- */
static void vrect(int vx, int vy, int vw, int vh, uint32_t c)
{
    if (vw <= 0 || vh <= 0) return;
    fill_rect(OX + (uint32_t)vx * S, OY + (uint32_t)vy * S, (uint32_t)vw * S, (uint32_t)vh * S, c);
}

static void cfill(int cx, int cy, int cw, int ch, uint32_t c)
{
    vrect(cx * CW, cy * CH, cw * CW, ch * CH, c);
}

static void gchar(int cx, int cy, char ch, uint32_t fg, uint32_t bg)
{
    const uint8_t *g = font8x18[(uint8_t)ch];
    int px = cx * CW, py = cy * CH;
    vrect(px, py, CW, CH, bg);
    for (int r = 0; r < CH; r++) {
        uint8_t bits = g[r];
        if (!bits) continue;
        for (int b = 0; b < 8; ) {                  /* відрізок підряд встановлених біт -> один прямокутник */
            if (!(bits & (0x80 >> b))) { b++; continue; }
            int e = b;
            while (e < 8 && (bits & (0x80 >> e))) e++;
            vrect(px + b, py + r, e - b, 1, fg);
            b = e;
        }
    }
}

static void gtext(int cx, int cy, const char *s, uint32_t fg, uint32_t bg)
{
    for (; *s && cx < GCOLS; s++, cx++) gchar(cx, cy, *s, fg, bg);
}

/* подвійна рамка: дві лінії по 1 віртуальному пікселю, між ними 2px */
static void dbox(int cx, int cy, int cw, int ch, uint32_t c)
{
    int x0 = cx * CW + 3,           y0 = cy * CH + 4;
    int x1 = (cx + cw) * CW - 4,    y1 = (cy + ch) * CH - 5;   /* включно */
    for (int k = 0; k < 2; k++) {
        int d = k * 3;
        vrect(x0 + d, y0 + d, (x1 - x0 + 1) - 2 * d, 1, c);
        vrect(x0 + d, y1 - d, (x1 - x0 + 1) - 2 * d, 1, c);
        vrect(x0 + d, y0 + d, 1, (y1 - y0 + 1) - 2 * d, c);
        vrect(x1 - d, y0 + d, 1, (y1 - y0 + 1) - 2 * d, c);
    }
}

static void hline(int cx, int cy, int cw, uint32_t c)
{
    vrect(cx * CW, cy * CH + CH / 2, cw * CW, 1, c);
}

/* ---------- верхній/нижній рядок з патерном і заголовком ---------- */
static void pattern_cell(int cx, int cy)
{
    int seg = (cx / 6) & 3;
    int px = cx * CW, py = cy * CH;
    cfill(cx, cy, 1, 1, COL_BG);
    if (seg == 1 || seg == 3) {                 /* суцільний світліший блок */
        vrect(px, py, CW, CH, seg == 1 ? COL_SHADE : COL_DIM);
    } else {                                    /* шахівниця 1x1 */
        for (int y = 0; y < CH; y++)
            for (int x = (y & 1); x < CW; x += 2)
                vrect(px + x, py + y, 1, 1, seg == 0 ? COL_DIM : COL_SHADE);
    }
}

static void title_bar(int row, const char *title)
{
    for (int x = 0; x < GCOLS; x++) pattern_cell(x, row);
    if (!title) return;
    int len = 0; while (title[len]) len++;
    int sx = (GCOLS - len) / 2;
    cfill(sx - 1, row, len + 2, 1, COL_FG);
    gtext(sx, row, title, COL_BG, COL_FG);
}

static void base_screen(void)
{
    fill_rect(0, 0, framebuffer_width, framebuffer_height, COL_BLACK);
    cfill(0, 0, GCOLS, GROWS, COL_BG);
    title_bar(0, "MerdenOS Setup");
    title_bar(GROWS - 1, 0);
}

/* ---------- маленькі утиліти (libc нема) ---------- */
static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }

static void scopy(char *d, const char *s, int max)
{
    int i = 0;
    for (; s[i] && i < max - 1; i++) d[i] = s[i];
    d[i] = 0;
}

static void sappend(char *d, const char *s, int max)
{
    int n = slen(d), i = 0;
    for (; s[i] && n + i < max - 1; i++) d[n + i] = s[i];
    d[n + i] = 0;
}

static void u32s(uint32_t v, char *out)
{
    char t[12]; int n = 0;
    if (!v) t[n++] = '0';
    while (v) { t[n++] = (char)('0' + v % 10); v /= 10; }
    for (int i = 0; i < n; i++) out[i] = t[n - 1 - i];
    out[n] = 0;
}

enum { K_NONE = 0, K_UP = 1, K_DOWN, K_ENTER, K_ESC, K_Y, K_N, K_OTHER, K_CHAR, K_BKSP, K_TAB };

static int key_ch, key_shift, key_text;     /* key_text=1: Y/N вважаються літерами */

static const char sc_map[0x3A] = {
    0,0,'1','2','3','4','5','6','7','8','9','0','-','=',0,0,
    'q','w','e','r','t','y','u','i','o','p','[',']',0,0,'a','s',
    'd','f','g','h','j','k','l',';','\'','`',0,'\\','z','x','c','v',
    'b','n','m',',','.','/',0,'*',0,' '
};

static int key_poll(void)
{
    static int e0;
    uint8_t s = inb(0x64);
    if (!(s & 1)) return K_NONE;
    if (s & 0x20) { ps2_mouse_feed(inb(0x60)); return K_NONE; }
    uint8_t sc = inb(0x60);
    if (sc == 0xE0) { e0 = 1; return K_NONE; }
    int ext = e0; e0 = 0;
    if (sc & 0x80) {
        if ((sc & 0x7F) == 0x2A || (sc & 0x7F) == 0x36) key_shift = 0;
        return K_NONE;
    }
    if (ext) {
        if (sc == 0x48) return K_UP;
        if (sc == 0x50) return K_DOWN;
        return K_NONE;
    }
    switch (sc) {
    case 0x1C: return K_ENTER;
    case 0x01: return K_ESC;
    case 0x0E: return K_BKSP;
    case 0x0F: return K_TAB;
    case 0x2A: case 0x36: key_shift = 1; return K_NONE;
    case 0x1D: case 0x38: case 0x3A: return K_NONE;
    }
    if (!key_text) {
        if (sc == 0x15) return K_Y;
        if (sc == 0x31) return K_N;
    }
    if (sc < sizeof sc_map && sc_map[sc]) {
        key_ch = sc_map[sc];
        if (key_shift && key_ch == '-') key_ch = '_';
        return K_CHAR;
    }
    return K_OTHER;
}

static int key_wait(void)
{
    int k;
    while ((k = key_poll()) == K_NONE) __asm__ volatile ("pause");
    return k;
}

static void key_flush(void)
{
    for (int i = 0; i < 64 && (inb(0x64) & 1); i++) (void)inb(0x60);
}

/* ---------- образи GRUB, вбудовані збіркою (Makefile: grub-blobs, objcopy) ---------- */
extern const uint8_t _binary_grub_bios_boot_bin_start[], _binary_grub_bios_boot_bin_end[];
extern const uint8_t _binary_grub_bios_core_bin_start[], _binary_grub_bios_core_bin_end[];
extern const uint8_t _binary_grub_efi_bin_start[],       _binary_grub_efi_bin_end[];
extern const uint8_t _binary_grub_installed_cfg_start[], _binary_grub_installed_cfg_end[];

static int payload_get(install_payload_t *p)
{
    uint32_t lo, hi;
    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
    p->kernel = bootmod_find("kernel.bin", &p->kernel_size);
    p->grub_cfg = _binary_grub_installed_cfg_start;
    p->grub_cfg_size = (uint32_t)(_binary_grub_installed_cfg_end - _binary_grub_installed_cfg_start);
    p->bios_boot = _binary_grub_bios_boot_bin_start;
    p->bios_boot_size = (uint32_t)(_binary_grub_bios_boot_bin_end - _binary_grub_bios_boot_bin_start);
    p->bios_core = _binary_grub_bios_core_bin_start;
    p->bios_core_size = (uint32_t)(_binary_grub_bios_core_bin_end - _binary_grub_bios_core_bin_start);
    p->efi = _binary_grub_efi_bin_start;
    p->efi_size = (uint32_t)(_binary_grub_efi_bin_end - _binary_grub_efi_bin_start);
    p->disk_sig = lo ^ (hi * 2654435761u) ^ 0x4D524E21u;
    p->label = "MERDENOS";
    return p->kernel != 0 && p->kernel_size != 0;
}

/* ---------- список пунктів ---------- */
#define MAX_USB MSC_MAX
#define MAX_ENTRIES (IDE_MAX_DRIVES + MAX_USB)

enum { KIND_IDE, KIND_USB };

typedef struct {
    char     name[28];     /* рядок у списку */
    int      kind;
    int      index;        /* номер hdN / usbN */
    char     model[41];
    uint32_t mb;
    blockdev_t bd;
    char     reason[44];   /* не порожньо — встановлення сюди неможливе, і чому */
} entry_t;

static entry_t entries[MAX_ENTRIES];
static int     nentries;

static void add_entry(const char *prefix, int idx, const char *what, int kind,
                      const blockdev_t *bd, const char *model)
{
    entry_t *e = &entries[nentries++];
    char num[12];
    scopy(e->name, prefix, sizeof e->name);
    u32s((uint32_t)idx, num);  sappend(e->name, num, sizeof e->name);
    sappend(e->name, what, sizeof e->name);
    e->kind = kind; e->index = idx; e->bd = *bd; e->reason[0] = 0;
    e->mb = (uint32_t)(((uint64_t)bd->block_count * bd->block_size) >> 20);
    scopy(e->model, model, sizeof e->model);

    if (bd->block_size != 512)                    scopy(e->reason, "Sector size is not 512 bytes", sizeof e->reason);
    else if (bd->read_only)                       scopy(e->reason, "Disk is write-protected", sizeof e->reason);
    else if (e->mb < INST_MIN_MB)                 scopy(e->reason, "Too small (need 128 MB)", sizeof e->reason);
    else if (installer_is_live_medium(&e->bd))    scopy(e->reason, "This is the medium you booted from", sizeof e->reason);
}

static void build_entries(void)
{
    nentries = 0;
    for (int d = 0; d < IDE_MAX_DRIVES; d++) {
        blockdev_t *bd = ide_blockdev(d);          /* NULL: слота нема або це CD/DVD */
        if (!bd) continue;
        add_entry("[hd", d, "] IDE disk", KIND_IDE, bd, (const char *)ide_devices[d].Model);
    }
    for (int i = 0; i < usb_msc_count() && i < MAX_USB; i++) {
        usb_msc_t *m = usb_msc_get(i);
        if (!m) continue;
        blockdev_t bd;
        bd.ctx = m; bd.block_size = m->block_size; bd.block_count = m->block_count;
        bd.read = usb_msc_read; bd.write = usb_msc_write; bd.flush = usb_msc_sync;
        bd.read_only = m->write_protected;
        char model[41];
        scopy(model, m->vendor, sizeof model); sappend(model, " ", sizeof model);
        sappend(model, m->product, sizeof model);
        add_entry("[usb", i, "] USB flash", KIND_USB, &bd, model);
    }
}

/* ---------- піктограма ---------- */
static void draw_icon(int live)
{
    int x = 38 * CW + 20, y = 4 * CH + 4;
    vrect(x + 10, y + 10, 110, 122, 0x555555);
    vrect(x,      y,      110, 122, COL_FG);
    vrect(x + 12, y + 10, 86,  32,  COL_DIM);
    vrect(x + 22, y + 56, 66,  36,  COL_DIM);
    vrect(x,      y + 104, 110, CH, 0x00AA00);
    const char *t = live ? "Live" : "MerdenOS";
    int tl = slen(t);
    gtext((x + (110 - tl * CW) / 2) / CW, (y + 104) / CH, t, COL_FG, 0x00AA00);
}

static void draw_list(int sel)
{
    cfill(2, 4, 31, 16, COL_BG);
    for (int i = 0; i < nentries; i++) {
        int hl = (i == sel);
        uint32_t fg = hl ? COL_BLACK : COL_FG, bg = hl ? COL_DIM : COL_BG;
        cfill(3, 5 + i, 30, 1, bg);
        gchar(3, 5 + i, hl ? '>' : ' ', fg, bg);
        gtext(5, 5 + i, entries[i].name, fg, bg);
    }
}

static void draw_info(int sel)
{
    entry_t *e = &entries[sel];
    cfill(38, 3, 40, 19, COL_BG);
    gtext(38, 3, "Selected:", COL_DIM, COL_BG);
    draw_icon(0);

    char num[12];
    char dn[16];
    scopy(dn, e->kind == KIND_USB ? "usb" : "hd", sizeof dn);
    u32s((uint32_t)e->index, num);  sappend(dn, num, sizeof dn);
    gtext(38, 12, "Drive:", COL_FG, COL_BG);   gtext(46, 12, dn, COL_FG, COL_BG);
    gtext(38, 13, "Model:", COL_FG, COL_BG);   gtext(46, 13, e->model, COL_FG, COL_BG);
    gtext(38, 14, "Size: ", COL_FG, COL_BG);
    u32s(e->mb, num); sappend(num, " MB", sizeof num);
    gtext(46, 14, num, COL_FG, COL_BG);
    if (e->reason[0]) {
        gtext(38, 17, "Cannot install here:", COL_RED, COL_BG);
        gtext(38, 18, e->reason, COL_RED, COL_BG);
    } else {
        gtext(38, 17, "Enter: install MerdenOS to this disk", COL_GREEN, COL_BG);
        gtext(38, 18, e->kind == KIND_USB ? "(bootable USB flash, BIOS + UEFI)" : "(bootable disk, BIOS + UEFI)", COL_DIM, COL_BG);
    }
}

static void draw_select_screen(int sel)
{
    base_screen();
    dbox(1, 2, 33, 21, COL_FG);
    dbox(35, 2, 44, 21, COL_FG);
    gtext(3, 3, "Select a disk:", COL_DIM, COL_BG);
    gtext(1, GROWS - 2, "Up/Down: Select   Enter: Install   Esc: Back", COL_FG, COL_BG);
    draw_list(sel);
    draw_info(sel);
}

/* ---------- екрани ---------- */
static void screen_welcome(void)
{
    base_screen();
    dbox(2, 3, 48, 9, COL_FG);
    gtext(4, 4, "Welcome to the MerdenOS installation", COL_FG, COL_BG);
    gtext(4, 5, "and configuration wizard!", COL_FG, COL_BG);
    hline(3, 6, 46, COL_FG);
    gtext(4, 7, "Now the basic setup of the MerdenOS", COL_FG, COL_BG);
    gtext(4, 8, "operating system will be performed.", COL_FG, COL_BG);
    hline(3, 9, 46, COL_FG);
    gtext(4, 10, "Press any key to continue", COL_FG, COL_BG);
    dbox(2, GROWS - 4, GCOLS - 4, 3, COL_FG);
    gtext(4, GROWS - 3, "welcome", COL_FG, COL_BG);
    key_flush();
    key_wait();
}

static void message_box(const char *l1, const char *l2, const char *l3, uint32_t col)
{
    cfill(14, 9, 52, 8, COL_BG);
    dbox(14, 9, 52, 8, col);
    gtext(16, 10, l1, col, COL_BG);
    if (l2) gtext(16, 12, l2, COL_FG, COL_BG);
    if (l3) gtext(16, 13, l3, COL_FG, COL_BG);
    gtext(16, 15, "Press any key", COL_DIM, COL_BG);
}

static int confirm_erase(const entry_t *e)
{
    char l2[64], num[12];
    scopy(l2, "All data on ", sizeof l2);
    sappend(l2, e->kind == KIND_USB ? "usb" : "hd", sizeof l2);
    u32s((uint32_t)e->index, num);  sappend(l2, num, sizeof l2);
    sappend(l2, " will be erased!", sizeof l2);
    char l3[64];
    scopy(l3, e->model, sizeof l3);
    message_box("WARNING", l2, l3, COL_RED);
    gtext(16, 15, "Continue?  Y - yes   N - no       ", COL_FG, COL_BG);
    for (;;) {
        int k = key_wait();
        if (k == K_Y) return 1;
        if (k == K_N || k == K_ESC) return 0;
    }
}

/* ---------- прогрес ---------- */
#define BAR_X 15
#define BAR_W 50
static const char *last_step;
static int         last_cells = -1;

static void progress_screen(void)
{
    base_screen();
    cfill(10, 8, 60, 9, COL_BG);
    dbox(10, 8, 60, 9, COL_FG);
    gtext(12, 9, "Installing MerdenOS. Do not remove the disk or", COL_FG, COL_BG);
    gtext(12, 10, "turn off the power.", COL_FG, COL_BG);
    last_step = 0; last_cells = -1;
}

static void ui_progress(void *arg, const char *step, int pct)
{
    (void)arg;
    if (step != last_step) {
        cfill(12, 12, 56, 1, COL_BG);
        gtext(12, 12, step, COL_GREEN, COL_BG);
        last_step = step;
    }
    int cells = pct * BAR_W / 100;
    if (cells != last_cells) {
        cfill(BAR_X, 14, BAR_W, 1, 0x555555);
        cfill(BAR_X, 14, cells, 1, COL_GREEN);
        last_cells = cells;
    }
}

static void error_box(int rc)
{
    char l3[48] = "", num[12];
    if (rc == INST_E_FS) {
        scopy(l3, "FAT error code ", sizeof l3);
        u32s((uint32_t)(-installer_fat_error()), num); sappend(l3, num, sizeof l3);
    }
    message_box("Installation FAILED", installer_strerror(rc), l3[0] ? l3 : 0, COL_RED);
    key_flush();
    key_wait();
}

static uint32_t cfg_render(char *out, uint32_t cap,
                           const uint8_t *t, uint32_t n);

/* 1 — встановлено (і користувач перезавантажив/продовжує), 0 — ні */
static int setup_install(const entry_t *e)
{
    if (e->reason[0]) {
        message_box("Cannot install on this disk", e->reason, 0, COL_RED);
        key_flush(); key_wait();
        return 0;
    }
    static install_payload_t pl;
    if (!payload_get(&pl)) {
        message_box("Installation is not available", "The bootloader did not provide kernel.bin.", 0, COL_RED);
        key_flush(); key_wait();
        return 0;
    }

    static char cfg_buf[512];
    uint32_t cn = cfg_render(cfg_buf, sizeof cfg_buf, pl.grub_cfg, pl.grub_cfg_size);
    if (!cn) { message_box("Installation is not available", "grub.cfg template is too large.", 0, COL_RED); key_flush(); key_wait(); return 0; }
    pl.grub_cfg = (const uint8_t *)cfg_buf;
    pl.grub_cfg_size = cn;

    if (!pl.bios_core_size || !pl.bios_boot_size) {
        message_box("Installation is not available", "This build has no GRUB. Install grub-pc-bin and", "grub-efi-amd64-bin, then rebuild.", COL_RED);
        key_flush(); key_wait();
        return 0;
    }
    if (!pl.efi_size) pl.efi = 0;

    progress_screen();
    int rc = installer_run((blockdev_t *)&e->bd, e->kind == KIND_USB, &pl, ui_progress, 0);
    if (rc != INST_OK) { error_box(rc); return 0; }

    message_box("Installation complete", "Remove the installation medium,", "then press Enter to restart.", COL_GREEN);
    gtext(16, 15, "                                ", COL_FG, COL_BG);
    key_flush();
    /* Старі змонтовані копії цього диска в usbfs тепер застарілі, тому "продовжити live" не пропонуємо */
    while (key_wait() != K_ENTER) { }
    acpi_reboot();
    return 1;
}

/* ---------- крок 1: імʼя користувача і комп'ютера ---------- */
static void draw_field(int row, const char *label, const char *val, int active)
{
    gtext(6, row, label, COL_FG, COL_BG);
    uint32_t bg = active ? COL_FG : COL_DIM;
    cfill(24, row, 18, 1, bg);
    gtext(25, row, val, COL_BLACK, bg);
    if (active) gchar(25 + slen(val), row, '_', COL_BLACK, bg);
}

static void name_static(void)
{
    base_screen();
    dbox(2, 3, 60, 14, COL_FG);
    gtext(4, 4, "Who will use this computer?", COL_FG, COL_BG);
    hline(3, 5, 58, COL_FG);
    gtext(6, 7, "Username:", COL_FG, COL_BG);
    gtext(6, 9, "Computer name:", COL_FG, COL_BG);
    gtext(4, 12, "Letters a-z, digits, '-' and '_' only (max 15).", COL_DIM, COL_BG);
    gtext(4, 14, "You will see:", COL_DIM, COL_BG);
    gtext(1, GROWS - 2, "Tab: Next field   Enter: Continue   Esc: Defaults", COL_FG, COL_BG);
}

static void name_dynamic(char *const f[2], int cur)
{
    draw_field(7,  "Username:",      f[0], cur == 0);
    draw_field(9,  "Computer name:", f[1], cur == 1);
    char t[48]; scopy(t, f[0], sizeof t); sappend(t, "@", sizeof t); sappend(t, f[1], sizeof t);
    cfill(18, 14, 40, 1, COL_BG);
    gtext(18, 14, t, COL_GREEN, COL_BG);
}

static void screen_name(void)
{
    char *f[2] = { g_cfg.user, g_cfg.host };
    int cur = 0;
    key_text = 1;
    name_static();                                /* статика — один раз */
    for (;;) {
        name_dynamic(f, cur);                     /* лише поля і рядок "You will see" */

        int k = key_wait();
        int n = slen(f[cur]);
        if (k == K_CHAR) {
            char c = (char)key_ch;
            if (((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_') && n < 15) {
                f[cur][n] = c; f[cur][n + 1] = 0;
            }
        }
        else if (k == K_BKSP) { if (n) f[cur][n - 1] = 0; }
        else if (k == K_TAB || k == K_UP || k == K_DOWN) cur ^= 1;
        else if (k == K_ENTER) {
            if (!f[cur][0]) continue;
            if (cur == 0) cur = 1; else break;
        }
        else if (k == K_ESC) { cfg_defaults(); break; }
    }
    key_text = 0;
}

/* ---------- крок 2: стиль промта з превʼю ---------- */
static const char *pname[PROMPT_COUNT] = {
    "Kali (two lines)", "Classic", "Minimal", "Brackets"
};

static void draw_prompt_preview(int sel)
{
    char a[48] = "", b[48] = "";
    cfill(37, 5, 40, 8, COL_BLACK);
    switch (sel) {
    case PROMPT_KALI:
        scopy(a, "+--{", sizeof a); sappend(a, g_cfg.user, sizeof a);
        sappend(a, "@", sizeof a);  sappend(a, g_cfg.host, sizeof a); sappend(a, "}-{/}", sizeof a);
        scopy(b, "+->> ", sizeof b);
        break;
    case PROMPT_CLASSIC:
        scopy(a, g_cfg.user, sizeof a); sappend(a, "@", sizeof a);
        sappend(a, g_cfg.host, sizeof a); sappend(a, ":/$ ", sizeof a);
        break;
    case PROMPT_MINIMAL:
        scopy(a, g_cfg.user, sizeof a); sappend(a, " > ", sizeof a);
        break;
    case PROMPT_BRACKET:
        scopy(a, "[", sizeof a); sappend(a, g_cfg.user, sizeof a); sappend(a, "@", sizeof a);
        sappend(a, g_cfg.host, sizeof a); sappend(a, " /]$ ", sizeof a);
        break;
    }
    gtext(39, 6, a, COL_GREEN, COL_BLACK);
    if (b[0]) gtext(39, 7, b, COL_GREEN, COL_BLACK);
    gtext(39, 8, "ls", COL_FG, COL_BLACK);
    gtext(37, 14, "(the real shell uses box-drawing", COL_DIM, COL_BG);
    gtext(37, 15, " characters and colours)", COL_DIM, COL_BG);
}

static void prompt_static(void)
{
    base_screen();
    dbox(1, 2, 33, 21, COL_FG);
    dbox(35, 2, 44, 21, COL_FG);
    gtext(3, 3, "Choose your prompt:", COL_DIM, COL_BG);
    gtext(37, 3, "Preview:", COL_DIM, COL_BG);
    gtext(1, GROWS - 2, "Up/Down: Select   Enter: Next   Esc: Back", COL_FG, COL_BG);
}

static void prompt_list(int sel)
{
    for (int i = 0; i < PROMPT_COUNT; i++) {
        int hl = (i == sel);
        uint32_t fg = hl ? COL_BLACK : COL_FG, bg = hl ? COL_DIM : COL_BG;
        cfill(3, 5 + i, 30, 1, bg);
        gchar(3, 5 + i, hl ? '>' : ' ', fg, bg);
        gtext(5, 5 + i, pname[i], fg, bg);
    }
}

static int screen_prompt(void)         /* 1 - далі, 0 - назад */
{
    int sel = g_cfg.prompt;
    prompt_static();
    prompt_list(sel);
    draw_prompt_preview(sel);
    for (;;) {
        int k = key_wait();
        int old = sel;
        if (k == K_UP && sel > 0) sel--;
        else if (k == K_DOWN && sel < PROMPT_COUNT - 1) sel++;
        else if (k == K_ENTER) { g_cfg.prompt = sel; return 1; }
        else if (k == K_ESC) return 0;
        if (sel != old) { prompt_list(sel); draw_prompt_preview(sel); }
    }
}

/* ---------- підстановка @ARGS@ у grub.cfg ---------- */
static uint32_t cfg_render(char *out, uint32_t cap, const uint8_t *t, uint32_t n)
{
    char a[64], num[12];
    scopy(a, "user=", sizeof a);   sappend(a, g_cfg.user, sizeof a);
    sappend(a, " host=", sizeof a); sappend(a, g_cfg.host, sizeof a);
    sappend(a, " prompt=", sizeof a);
    u32s((uint32_t)g_cfg.prompt, num); sappend(a, num, sizeof a);
    uint32_t al = (uint32_t)slen(a), o = 0;
    for (uint32_t i = 0; i < n; ) {
        if (i + 6 <= n && t[i]=='@' && t[i+1]=='A' && t[i+2]=='R' && t[i+3]=='G' && t[i+4]=='S' && t[i+5]=='@') {
            if (o + al >= cap) return 0;
            for (uint32_t k = 0; k < al; k++) out[o++] = a[k];
            i += 6;
        } else {
            if (o + 1 >= cap) return 0;
            out[o++] = (char)t[i++];
        }
    }
    return o;
}

/* ---------- крок 1: встановлювати чи Live ---------- */
#define MODE_INSTALL 0
#define MODE_LIVE    1
#define STEP_BACK   (-1)

static void mode_static(void)
{
    base_screen();
    dbox(1, 2, 33, 21, COL_FG);
    dbox(35, 2, 44, 21, COL_FG);
    gtext(3, 3, "What do you want to do?", COL_DIM, COL_BG);
    gtext(38, 3, "Selected:", COL_DIM, COL_BG);
    gtext(1, GROWS - 2, "Up/Down: Select   Enter: Next   Esc: Skip setup", COL_FG, COL_BG);
}

static void mode_list(int sel)
{
    static const char *const mname[2] = { "Install MerdenOS", "Try MerdenOS (Live)" };
    for (int i = 0; i < 2; i++) {
        int hl = (i == sel);
        uint32_t fg = hl ? COL_BLACK : COL_FG, bg = hl ? COL_DIM : COL_BG;
        cfill(3, 5 + i, 30, 1, bg);
        gchar(3, 5 + i, hl ? '>' : ' ', fg, bg);
        gtext(5, 5 + i, mname[i], fg, bg);
    }
}

static void mode_info(int sel)
{
    cfill(38, 4, 40, 17, COL_BG);                 /* лише права панель, не весь екран */
    draw_icon(sel == MODE_LIVE);
    if (sel == MODE_LIVE) {
        gtext(38, 13, "Try MerdenOS without installing", COL_FG, COL_BG);
        gtext(38, 15, "The system runs from RAM.", COL_DIM, COL_BG);
        gtext(38, 16, "Nothing is written to any disk.", COL_DIM, COL_BG);
    } else {
        gtext(38, 13, "Install MerdenOS to a disk", COL_FG, COL_BG);
        gtext(38, 15, "You will choose a username and a", COL_DIM, COL_BG);
        gtext(38, 16, "prompt style, then the disk.", COL_DIM, COL_BG);
    }
    gtext(38, 19, "Press Enter to continue.", COL_GREEN, COL_BG);
}

static int screen_mode(void)
{
    int sel = MODE_INSTALL;
    mode_static();
    mode_list(sel);
    mode_info(sel);
    for (;;) {
        int k = key_wait();
        int old = sel;
        if (k == K_UP && sel > 0) sel--;
        else if (k == K_DOWN && sel < 1) sel++;
        else if (k == K_ENTER) return sel;
        else if (k == K_ESC) return STEP_BACK;
        if (sel != old) { mode_list(sel); mode_info(sel); }   /* перемальовуємо тільки при зміні */
    }
}

/* ---------- крок 4: вибір диска (лише для Install) ---------- */
/* SETUP_DONE — встановлено; STEP_BACK — користувач повернувся назад (Esc) або дисків нема */
static int screen_disks(void)
{
    build_entries();
    if (!nentries) {
        message_box("No disks found", "Connect a disk or a USB flash drive", "and start the setup again.", COL_RED);
        key_flush(); key_wait();
        return STEP_BACK;
    }

    int sel = 0;
    draw_select_screen(sel);
    key_flush();

    for (;;) {
        int k = key_wait();
        int old = sel;
        if (k == K_UP && sel > 0) sel--;
        else if (k == K_DOWN && sel < nentries - 1) sel++;
        else if (k == K_ESC) return STEP_BACK;
        else if (k == K_ENTER) {
            if (!entries[sel].reason[0] && !confirm_erase(&entries[sel])) { draw_select_screen(sel); continue; }
            if (setup_install(&entries[sel])) return SETUP_DONE;
            draw_select_screen(sel);
            continue;
        }
        if (sel != old) { draw_list(sel); draw_info(sel); }
    }
}

/* ---------- публічна точка входу ---------- */
int merden_setup(void)
{
    if (framebuffer_addr == 0 || framebuffer_bpp != 32) return SETUP_LIVE;
    uint32_t ksz;
    if (!bootmod_find("kernel.bin", &ksz)) return SETUP_LIVE;   /* вже встановлена система — без Setup */

    uint32_t sx = framebuffer_width / VW, sy = framebuffer_height / VH;
    S = sx < sy ? sx : sy;
    if (S < 1) S = 1;
    OX = (framebuffer_width  - VW * S) / 2;
    OY = (framebuffer_height - VH * S) / 2;

    screen_welcome();

    int step = 0, mode = MODE_INSTALL;
    for (;;) {
        if (step == 0) {                                  /* Install чи Live */
            mode = screen_mode();
            if (mode == STEP_BACK) return SETUP_LIVE;     /* Esc: пропустити Setup */
            step = 1;
        }
        else if (step == 1) {                             /* нік і імʼя комп'ютера */
            screen_name();
            step = 2;
        }
        else if (step == 2) {                             /* стиль промта */
            if (!screen_prompt()) { step = 1; continue; }
            if (mode == MODE_LIVE) return SETUP_LIVE;     /* Live: диск не потрібен */
            step = 3;
        }
        else {                                            /* вибір диска — лише Install */
            int r = screen_disks();
            if (r == STEP_BACK) { step = 2; continue; }
            return r;
        }
    }
}