/* theme.h — колірні теми MerdenOS: шпалери + палітра панелі, вікон, меню і терміналу.
 *
 * Тема = шпалери і набір кольорів, підібраних під них. Перемикання (theme_set) міняє все одразу:
 * панель задач, рамки й заголовки вікон, меню застосунків, термінали (разом з уже надрукованим текстом).
 * Прозорість терміналу — окреме налаштування (theme_set_alpha_pct), не залежить від теми.
 */
#ifndef MERDEN_THEME_H
#define MERDEN_THEME_H

#include <stdint.h>

typedef struct {
    const char *name;
    /* панель задач і загальні кольори */
    uint32_t panel;        /* фон панелі задач */
    uint32_t line;         /* роздільна лінія, неактивні елементи */
    uint32_t text;         /* текст на панелі */
    uint32_t dim;          /* приглушений текст (неактивні робочі столи) */
    uint32_t accent;       /* активна рамка вікна, активний робочий стіл, промт, курсор */
    uint32_t accent_off;   /* рамка неактивного вікна */
    uint32_t on_accent;    /* текст на кольорі accent */
    /* заголовок вікна */
    uint32_t title_on, title_off, title_text;
    /* термінал */
    uint32_t term_bg, term_fg, term_prompt, term_user, term_dir;
    /* шпалери: PNG, вбудований у ядро. wp_end == 0 -> розмір у wallpaper_size */
    const uint8_t *wp, *wp_end;
} theme_t;

/* похідні кольори меню застосунків (рахуються з теми) */
typedef struct { uint32_t panel, border, search, card, card_on, text, dim, thumb; } menu_pal_t;

#define THEME_DEFAULT    0      /* тема за замовчуванням (індекс у таблиці) */
#define THEME_ALPHA_MAX  60     /* макс. прозорість, %: далі текст терміналу зникає разом із фоном */
#define THEME_ALPHA_DEF  15     /* як було раніше: GUI_TERMINAL_ALPHA 217 з 255 */

extern const theme_t *g_theme;  /* активна тема, ніколи не NULL */
extern menu_pal_t     g_menu_pal;

int            theme_count(void);
const theme_t *theme_get(int i);
int            theme_index(void);
void           theme_set(int i);          /* перемкнути тему: палітра + шпалери + термінали */
void           theme_apply_wallpaper(void);/* на старті GUI (після gui_init): шпалери й меню активної теми */

int  theme_alpha_pct(void);               /* 0..THEME_ALPHA_MAX, відсотки прозорості */
void theme_set_alpha_pct(int pct);
int  theme_term_alpha(void);              /* те саме у вигляді 0..255 для gui_window_set_alpha */

/* реалізовані в gui.c / terminal.c */
void gui_apply_terminal_alpha(void);
void gui_terminal_retheme(const theme_t *old_t, const theme_t *new_t);

#endif /* MERDEN_THEME_H */
