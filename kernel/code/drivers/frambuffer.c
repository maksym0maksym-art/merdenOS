#include <stdint.h>
#include "../../headers/framebuffer.h"
#include "../../fonts/fonts.h"

#define SCREEN_COLS 128
#define SCREEN_ROWS 42
#define HISTORY_ROWS 1000

typedef struct {
    uint32_t total_size;
    uint32_t reserved;
} multiboot2_info_t;

typedef struct {
    uint32_t type;
    uint32_t size;
} multiboot2_tag_t;

typedef struct {
    uint32_t type;
    uint32_t size;

    uint64_t framebuffer_addr;
    uint32_t framebuffer_pitch;
    uint32_t framebuffer_width;
    uint32_t framebuffer_height;
    uint8_t framebuffer_bpp;
    uint8_t framebuffer_type;
    uint16_t reserved;
} multiboot2_tag_framebuffer_t;

uint64_t framebuffer_addr = 0;
uint32_t framebuffer_width = 0;
uint32_t framebuffer_height = 0;
uint32_t framebuffer_pitch = 0;
uint8_t framebuffer_bpp = 0;

void framebuffer_init(uint32_t mbi_addr)
{
    multiboot2_info_t *mbi = (multiboot2_info_t *)mbi_addr;

    multiboot2_tag_t *tag =
        (multiboot2_tag_t *)(mbi_addr + 8);

    while (tag->type != 0)
    {
        if (tag->type == 8)
        {
            multiboot2_tag_framebuffer_t *fb =
                (multiboot2_tag_framebuffer_t *)tag;

            framebuffer_addr   = fb->framebuffer_addr;
            framebuffer_width  = fb->framebuffer_width;
            framebuffer_height = fb->framebuffer_height;
            framebuffer_pitch  = fb->framebuffer_pitch;
            framebuffer_bpp    = fb->framebuffer_bpp;

            return;
        }

        tag = (multiboot2_tag_t *)
            ((uint8_t *)tag + ((tag->size + 7) & ~7));
    }
}

extern uint64_t framebuffer_addr;
extern uint32_t framebuffer_width;
extern uint32_t framebuffer_height;
extern uint32_t framebuffer_pitch;

static inline void fb_fill_row(uint32_t *d, uint32_t c, uint32_t n)
{
    __asm__ volatile ("cld; rep stosl" : "+D"(d), "+c"(n) : "a"(c) : "memory");
}

void fill_screen(uint32_t color)
{
    uint8_t *fb = (uint8_t *)(uintptr_t)framebuffer_addr;

    for (uint32_t y = 0; y < framebuffer_height; y++)
        fb_fill_row((uint32_t *)(fb + y * framebuffer_pitch), color, framebuffer_width);
}

void put_pixel(uint32_t x, uint32_t y, uint32_t color)
{
    if (x >= framebuffer_width || y >=framebuffer_height)
    {
        return;
    }

    uint32_t *fb = (uint32_t *)(uintptr_t)framebuffer_addr;

    fb[(framebuffer_pitch / 4) * y + x] = color;
}

static void draw_glyph(char c, uint32_t x, uint32_t y, uint32_t fg, uint32_t bg)
{
    if (x + 8 > framebuffer_width || y + 18 > framebuffer_height)
    {
        /* клітинка частково за екраном: повільний шлях з обрізанням */
        const uint8_t *g = font8x18[(uint8_t)c];
        for (int row = 0; row < 18; row++)
            for (int col = 0; col < 8; col++)
                put_pixel(x + col, y + row, (g[row] & (0x80 >> col)) ? fg : bg);
        return;
    }

    const uint8_t *glyph = font8x18[(uint8_t)c];
    uint8_t *base = (uint8_t *)(uintptr_t)framebuffer_addr + y * framebuffer_pitch + x * 4;

    for (int row = 0; row < 18; row++)
    {
        uint32_t *p = (uint32_t *)(base + row * framebuffer_pitch);
        uint32_t bits = glyph[row];
        p[0] = (bits & 0x80) ? fg : bg;
        p[1] = (bits & 0x40) ? fg : bg;
        p[2] = (bits & 0x20) ? fg : bg;
        p[3] = (bits & 0x10) ? fg : bg;
        p[4] = (bits & 0x08) ? fg : bg;
        p[5] = (bits & 0x04) ? fg : bg;
        p[6] = (bits & 0x02) ? fg : bg;
        p[7] = (bits & 0x01) ? fg : bg;
    }
}

void draw_char(char c, uint32_t x, uint32_t y)
{
    draw_glyph(c, x, y, 0xFFFFFFFF, 0x00000000);
}

void color_draw_char(char c, uint32_t x, uint32_t y, uint32_t color)
{
    draw_glyph(c, x, y, color, 0x00000000);
}

void color_draw_char_bg(char c, uint32_t x, uint32_t y, uint32_t fg_color, uint32_t bg_color)
{
    draw_glyph(c, x, y, fg_color, bg_color);
}

void color_draw_string_bg(const char *str, uint32_t x, uint32_t y, uint32_t fg_color, uint32_t bg_color)
{
    while(*str)
    {
        color_draw_char_bg(*str, x, y, fg_color, bg_color);
        x += 8;
        str++;
    }
}

void fill_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color)
{
    if (x >= framebuffer_width || y >= framebuffer_height) return;
    if (w > framebuffer_width  - x) w = framebuffer_width  - x;
    if (h > framebuffer_height - y) h = framebuffer_height - y;

    uint8_t *row = (uint8_t *)(uintptr_t)framebuffer_addr + y * framebuffer_pitch + x * 4;
    for (uint32_t py = 0; py < h; py++, row += framebuffer_pitch)
        fb_fill_row((uint32_t *)row, color, w);
}

void color_draw_string(const char *str, uint32_t x, uint32_t y, uint32_t color)
{
    while(*str)
    {
        color_draw_char(*str, x, y, color);
        x += 8;
        str++;
    }
}

/* ------------------------------------------------------------------ */
/*  Write-combining для фреймбуфера (MTRR)                              */
/*  Без paging тип пам'яті задають лише MTRR. Якщо прошивка лишила      */
/*  відеопам'ять UC, кожен запис — окрема повільна транзакція на шині.  */
/*  WC збирає записи в пачки: копіювання кадру стає в рази швидшим.     */
/* ------------------------------------------------------------------ */
#define MSR_MTRRCAP      0x0FE
#define MSR_MTRR_DEFTYPE 0x2FF
#define MSR_MTRR_BASE(i) (0x200 + 2 * (i))
#define MSR_MTRR_MASK(i) (0x201 + 2 * (i))

static inline uint64_t fb_rdmsr(uint32_t msr)
{
    uint32_t lo, hi;
    __asm__ volatile ("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((uint64_t)hi << 32) | lo;
}

static inline void fb_wrmsr(uint32_t msr, uint64_t v)
{
    __asm__ volatile ("wrmsr" : : "c"(msr), "a"((uint32_t)v), "d"((uint32_t)(v >> 32)) : "memory");
}

static inline void fb_cpuid(uint32_t leaf, uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d)
{
    __asm__ volatile ("cpuid" : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d) : "a"(leaf), "c"(0));
}

int framebuffer_enable_wc(void)
{
    static int done = 0, result = 0;
    if (done) return result;
    done = 1;

    if (framebuffer_addr == 0 || framebuffer_addr >= 0x100000000ULL) return 0;

    uint32_t a, b, c, d;
    fb_cpuid(1, &a, &b, &c, &d);
    if (!(d & (1u << 12))) return 0;                     /* немає MTRR */

    uint32_t maxphys = 36;
    fb_cpuid(0x80000000u, &a, &b, &c, &d);
    if (a >= 0x80000008u) {
        fb_cpuid(0x80000008u, &a, &b, &c, &d);
        maxphys = a & 0xFF;
    }
    if (maxphys < 32 || maxphys > 52) return 0;

    uint64_t cap = fb_rdmsr(MSR_MTRRCAP);
    uint32_t vcnt = (uint32_t)(cap & 0xFF);
    if (!(cap & (1u << 10)) || vcnt == 0 || vcnt > 16) return 0;     /* WC не підтримується */

    uint64_t fb_size = (uint64_t)framebuffer_pitch * framebuffer_height;
    uint64_t base = framebuffer_addr & ~(uint64_t)0xFFF;
    uint64_t total = ((framebuffer_addr + fb_size + 0xFFF) & ~(uint64_t)0xFFF) - base;
    uint64_t end = base + total;
    uint64_t phys_mask = (maxphys >= 64) ? ~0ULL : ((1ULL << maxphys) - 1);

    /* Розкладаємо діапазон на вирівняні блоки 2^k (раніше вимагався один блок — якщо база фреймбуфера
     * не вирівняна за розміром, WC мовчки не вмикався і запис у відеопам'ять ішов у режимі UC: дуже повільно). */
    uint64_t cb[8], cs[8];
    int nchunk = 0;
    for (uint64_t a2 = base; a2 < end; ) {
        uint64_t sz = 1ULL << 12;
        while ((a2 & ((sz << 1) - 1)) == 0 && (sz << 1) <= end - a2) sz <<= 1;
        if (nchunk >= 8) return 0;
        cb[nchunk] = a2; cs[nchunk] = sz; nchunk++;
        a2 += sz;
    }

    int slots[8], nslots = 0;
    for (uint32_t i = 0; i < vcnt; i++) {
        uint64_t m = fb_rdmsr(MSR_MTRR_MASK(i));
        if (!(m & (1ULL << 11))) { if (nslots < nchunk) slots[nslots++] = (int)i; continue; }

        uint64_t eb = fb_rdmsr(MSR_MTRR_BASE(i));
        uint64_t em = m & phys_mask & ~0xFFFULL;
        uint64_t esz = ((~em) & phys_mask) + 1;
        uint64_t ebase = eb & phys_mask & ~0xFFFULL;
        if (ebase < end && ebase + esz > base) {
            if ((eb & 0xFF) == 1 && ebase <= base && ebase + esz >= end) return result = 1;   /* вже WC */
            return 0;                                         /* чужий запис (UC тощо) — не чіпаємо */
        }
    }
    if (nslots < nchunk) return 0;

    uint32_t eflags;
    __asm__ volatile ("pushf; pop %0; cli" : "=r"(eflags) : : "memory");

    uint32_t cr0;
    __asm__ volatile ("mov %%cr0, %0" : "=r"(cr0));
    __asm__ volatile ("mov %0, %%cr0; wbinvd" : : "r"((cr0 | (1u << 30)) & ~(1u << 29)) : "memory");   /* CD=1, NW=0 */

    uint64_t def = fb_rdmsr(MSR_MTRR_DEFTYPE);
    fb_wrmsr(MSR_MTRR_DEFTYPE, def & ~(1ULL << 11));      /* вимкнути MTRR на час зміни */

    for (int k = 0; k < nchunk; k++) {
        fb_wrmsr(MSR_MTRR_BASE(slots[k]), cb[k] | 1);                                   /* тип 1 = WC */
        fb_wrmsr(MSR_MTRR_MASK(slots[k]), ((~(cs[k] - 1)) & phys_mask & ~0xFFFULL) | (1ULL << 11));
    }

    __asm__ volatile ("wbinvd" ::: "memory");
    fb_wrmsr(MSR_MTRR_DEFTYPE, def | (1ULL << 11));
    __asm__ volatile ("mov %0, %%cr0" : : "r"(cr0) : "memory");

    if (eflags & 0x200u) __asm__ volatile ("sti" ::: "memory");
    return result = 1;
}

/* Швидкий замір запису у відеопам'ять (МБ/с). Псує вміст екрана — викликати перед першим кадром. */
uint32_t framebuffer_bench_mb_s(void)
{
    extern uint64_t i2c_now(void);
    extern uint32_t i2c_cycles_per_ms(void);
    if (framebuffer_addr == 0) return 0;
    uint32_t rows = framebuffer_height < 256 ? framebuffer_height : 256;
    uint64_t t0 = i2c_now();
    for (int rep = 0; rep < 4; rep++)
        for (uint32_t y = 0; y < rows; y++)
            fb_fill_row((uint32_t *)((uint8_t *)(uintptr_t)framebuffer_addr + y * framebuffer_pitch), 0, framebuffer_width);
    uint64_t dt = i2c_now() - t0;
    uint32_t cpus = i2c_cycles_per_ms() / 1000;      /* тактів на мкс */
    if (!cpus || dt > 0xFFFFFFFFull) return 1;       /* дуже повільно: > ~2 с на 16 МБ */
    uint32_t us = (uint32_t)dt / cpus;
    if (!us) return 0;
    uint32_t mb = (4u * rows * framebuffer_width * 4u) >> 20;
    return (mb * 1000000u) / us;
}
