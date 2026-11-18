#pragma once

#include <stdint.h>

/* Базовий шрифт 8x18 (CP1251) — залишається для сумісності зі старим кодом. */
extern const uint8_t font8x18[256][18];

/* Згенеровані шрифти (kernel/tools/ttf2font.py -> fonts_gen.c) */
extern const uint8_t font_mono_6x12[256][12];
extern const uint8_t font_mono_7x14[256][14];
extern const uint8_t font_bold_8x18[256][18];
extern const uint8_t font_mono_10x20[256][40];
extern const uint8_t font_big_12x24[256][48];
extern const uint8_t font_huge_16x32[256][64];
/* згладжений: 1 байт на піксель (покриття 0..255), гліф = w*h байтів */
extern const uint8_t font_ui_aa[256][12 * 24];

/* Опис шрифту. Гліф b лежить у data + b * h * bpr,
 * рядок — bpr байтів, старший біт = лівий піксель. */
typedef struct {
    const char    *name;
    uint8_t        w, h, bpr;
    const uint8_t *data;
    uint8_t        aa;      /* 1 — data це 8-бітне покриття, а не 1 біт/піксель */
} gui_font_t;

enum {
    FONT_DEFAULT = 0,   /* 8x18, старий */
    FONT_SMALL,         /* 6x12  */
    FONT_NORMAL,        /* 7x14  */
    FONT_BOLD,          /* 8x18 жирний */
    FONT_MEDIUM,        /* 10x20 */
    FONT_LARGE,         /* 12x24 жирний */
    FONT_HUGE,          /* 16x32 жирний */
    FONT_UI,            /* 12x24 згладжений (основний) */
    FONT_COUNT
};

extern const gui_font_t gui_fonts[FONT_COUNT];

static inline const gui_font_t *gui_font_get(int id)
{
    return &gui_fonts[(id >= 0 && id < FONT_COUNT) ? id : FONT_DEFAULT];
}

/* Основний шрифт інтерфейсу (GUI). Змінюється ТУТ: UI_FONT, UI_FONT_DATA, UI_FW, UI_FH.
 * Усі відступи (таскбар, заголовки, меню) рахуються від UI_FH/UI_FW.
 * font.c має _Static_assert, що розміри збігаються з таблицею шрифтів. */
#define UI_FONT      FONT_UI
#define UI_FONT_DATA font_ui_aa
#define UI_FONT_AA   1          /* 1 — згладжений (байт/піксель), 0 — бітовий */
#define UI_FW        12
#define UI_FH        24
