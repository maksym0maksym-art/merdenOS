#ifndef MERDEN_SETUP_H
#define MERDEN_SETUP_H

/* Результат merden_setup() */
#define SETUP_LIVE   0   /* "Try MerdenOS" або Esc — продовжити звичайне завантаження (GUI з RAM) */
#define SETUP_DONE   1   /* система встановлена на диск — можна продовжувати завантаження */

/* Екран "MerdenOS Setup". Малює напряму у framebuffer, керується з PS/2-клавіатури.
 * Викликати після framebuffer_init() та ide_init(), перед cmd_gui(). */
int merden_setup(void);

#endif
