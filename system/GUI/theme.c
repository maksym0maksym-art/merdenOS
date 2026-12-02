/* theme.c — таблиця тем і перемикання. Палітри підібрані під шпалери (контраст перевірено: текст ≥ 7:1). */
#include <stdint.h>
#include "theme.h"
#include "gui.h"
#include "../../kernel/images/wallpaper.h"

/* PNG-шпалери вбудовує Makefile через objcopy (файли .png у kernel/images/wp) */
extern const uint8_t _binary_rose_png_start[], _binary_rose_png_end[];
extern const uint8_t _binary_sakura_png_start[], _binary_sakura_png_end[];
extern const uint8_t _binary_amethyst_png_start[], _binary_amethyst_png_end[];
extern const uint8_t _binary_horizon_png_start[], _binary_horizon_png_end[];
extern const uint8_t _binary_angel_png_start[], _binary_angel_png_end[];
extern const uint8_t _binary_samurai_png_start[], _binary_samurai_png_end[];

static const theme_t themes[] = {
    { .name = "Merden Rose",
      .panel = 0x0F0F12, .line = 0x34343B, .text = 0xE4E4E8, .dim = 0x7B7B86,
      .accent = 0xEE3047, .accent_off = 0x7A1B28, .on_accent = 0xFFFFFF,
      .title_on = 0x080809, .title_off = 0x4E4E52, .title_text = 0xFFFFFF,
      .term_bg = 0x0F0F12, .term_fg = 0xE8E8EC, .term_prompt = 0xEE3047, .term_user = 0xEE3047, .term_dir = 0xC9C9D2,
      .wp = _binary_rose_png_start, .wp_end = _binary_rose_png_end },
    { .name = "Merden Gold",
      .panel = 0x1F1A0F, .line = 0x4A3F28, .text = 0xC8C8C8, .dim = 0x6A7080,
      .accent = 0xD4AF37, .accent_off = 0x8A7425, .on_accent = 0x101010,
      .title_on = 0x000000, .title_off = 0x6B7280, .title_text = 0xFFFFFF,
      .term_bg = 0x1F1A0F, .term_fg = 0xE8DFC8, .term_prompt = 0xD4AF37, .term_user = 0xD4AF37, .term_dir = 0xA8C686,
      .wp = wallpaper_data, .wp_end = 0 },
    { .name = "Moonlit Sakura",
      .panel = 0x0B0B0D, .line = 0x2C2C31, .text = 0xDCDCE0, .dim = 0x6E6E78,
      .accent = 0xE6ECF5, .accent_off = 0x8C939D, .on_accent = 0x0B0B0D,
      .title_on = 0x060607, .title_off = 0x49494C, .title_text = 0xFFFFFF,
      .term_bg = 0x0B0B0D, .term_fg = 0xDCDCE0, .term_prompt = 0xE6ECF5, .term_user = 0xE6ECF5, .term_dir = 0x9A9AA3,
      .wp = _binary_sakura_png_start, .wp_end = _binary_sakura_png_end },
    { .name = "Amethyst Forest",
      .panel = 0x181322, .line = 0x3A3052, .text = 0xE3DCF0, .dim = 0x8479A0,
      .accent = 0xB98FE6, .accent_off = 0x6B5499, .on_accent = 0x120D1C,
      .title_on = 0x0D0A12, .title_off = 0x544F5F, .title_text = 0xFFFFFF,
      .term_bg = 0x181322, .term_fg = 0xE8E0F4, .term_prompt = 0xC9A6F2, .term_user = 0xC9A6F2, .term_dir = 0x8FB0E8,
      .wp = _binary_amethyst_png_start, .wp_end = _binary_amethyst_png_end },
    { .name = "Red Horizon",
      .panel = 0x241012, .line = 0x57262A, .text = 0xF4E4D4, .dim = 0x9A7A72,
      .accent = 0xFFB74D, .accent_off = 0x9A6A2E, .on_accent = 0x241012,
      .title_on = 0x130809, .title_off = 0x624F4C, .title_text = 0xFFFFFF,
      .term_bg = 0x241012, .term_fg = 0xF6E6D2, .term_prompt = 0xFFB74D, .term_user = 0xFFB74D, .term_dir = 0x9BCB6A,
      .wp = _binary_horizon_png_start, .wp_end = _binary_horizon_png_end },
    { .name = "Graveyard Angel",
      .panel = 0x14171A, .line = 0x363C43, .text = 0xD6DCE2, .dim = 0x7A8590,
      .accent = 0xA9BCCB, .accent_off = 0x5E6C78, .on_accent = 0x101316,
      .title_on = 0x0B0C0E, .title_off = 0x4E5256, .title_text = 0xFFFFFF,
      .term_bg = 0x14171A, .term_fg = 0xDCE2E8, .term_prompt = 0xB4C7D6, .term_user = 0xB4C7D6, .term_dir = 0x8A98A5,
      .wp = _binary_angel_png_start, .wp_end = _binary_angel_png_end },
    { .name = "Ghost Samurai",
      .panel = 0x1E1311, .line = 0x4A2F29, .text = 0xF0E4D8, .dim = 0x937C70,
      .accent = 0xE4523F, .accent_off = 0x8A2F25, .on_accent = 0xFFFFFF,
      .title_on = 0x100A09, .title_off = 0x5D514C, .title_text = 0xFFFFFF,
      .term_bg = 0x1E1311, .term_fg = 0xF2E8DC, .term_prompt = 0xE4523F, .term_user = 0xE4523F, .term_dir = 0xDDB97F,
      .wp = _binary_samurai_png_start, .wp_end = _binary_samurai_png_end },
};
#define NTHEMES ((int)(sizeof themes / sizeof themes[0]))

static int cur_theme = THEME_DEFAULT;
const theme_t *g_theme = &themes[THEME_DEFAULT];

/* до першого theme_apply_wallpaper() меню має нейтральні кольори (як було раніше) */
menu_pal_t g_menu_pal = {
    .panel = 0x2B2B2B, .border = 0x5A5A5A, .search = 0x1C1C1C, .card = 0x3A3A3A,
    .card_on = 0x5C5C5C, .text = 0xEDEDED, .dim = 0x9A9A9A, .thumb = 0xB0B0B0
};

static int alpha_pct = THEME_ALPHA_DEF;

/* t/256: 0 -> a, 256 -> b */
static uint32_t mix(uint32_t a, uint32_t b, int t)
{
    uint32_t out = 0;
    for (int sh = 16; sh >= 0; sh -= 8) {
        int ca = (int)((a >> sh) & 255), cb = (int)((b >> sh) & 255);
        out |= (uint32_t)(ca + (cb - ca) * t / 256) << sh;
    }
    return out;
}

static void build_menu_pal(void)
{
    const theme_t *t = g_theme;
    g_menu_pal.panel   = mix(t->panel, 0xFFFFFF, 22);
    g_menu_pal.border  = mix(t->line, t->text, 40);
    g_menu_pal.search  = mix(t->panel, 0x000000, 110);
    g_menu_pal.card    = mix(t->panel, t->text, 36);
    g_menu_pal.card_on = mix(t->panel, t->accent, 110);
    g_menu_pal.text    = t->text;
    g_menu_pal.dim     = mix(t->dim, t->text, 90);
    g_menu_pal.thumb   = mix(t->line, t->text, 120);
}

int            theme_count(void)       { return NTHEMES; }
int            theme_index(void)       { return cur_theme; }
const theme_t *theme_get(int i)        { return (i >= 0 && i < NTHEMES) ? &themes[i] : 0; }

static void load_wallpaper(const theme_t *t)
{
    uint32_t size = t->wp_end ? (uint32_t)(t->wp_end - t->wp) : (uint32_t)wallpaper_size;
    gui_set_wallpaper(t->wp, size);
}

void theme_apply_wallpaper(void)
{
    build_menu_pal();
    load_wallpaper(g_theme);
}

void theme_set(int i)
{
    if (i < 0 || i >= NTHEMES || i == cur_theme) return;
    const theme_t *old = g_theme;
    cur_theme = i;
    g_theme = &themes[i];
    build_menu_pal();
    gui_terminal_retheme(old, g_theme);   /* перефарбувати вже надрукований текст */
    load_wallpaper(g_theme);              /* декодування PNG: кілька секунд на повільній машині */
    gui_invalidate_all();
}

int  theme_alpha_pct(void) { return alpha_pct; }

void theme_set_alpha_pct(int pct)
{
    if (pct < 0) pct = 0;
    if (pct > THEME_ALPHA_MAX) pct = THEME_ALPHA_MAX;
    if (pct == alpha_pct) return;
    alpha_pct = pct;
    gui_apply_terminal_alpha();
}

int  theme_term_alpha(void) { return 255 - alpha_pct * 255 / 100; }
