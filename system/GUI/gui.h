#ifndef GUI_H
#define GUI_H

#include <stdint.h>
#include "../../kernel/fonts/fonts.h"

#ifdef __cplusplus
extern "C" {
#endif


/* Розмір символу основного шрифту (клітинка) — для застосунків */
#define GUI_CHAR_W        UI_FW
#define GUI_CHAR_H        UI_FH

#define GUI_MAX_WINDOWS   16
#define GUI_MAX_WIDGETS   16

#define GUI_TITLE_H       (UI_FH + 8) 
#define GUI_TASKBAR_TOP   1
#define GUI_TASKBAR_H     (UI_FH + 16)  

#define GUI_TILING        1
#define GUI_TILE_GAP      14
#define GUI_TILE_OUT      14

typedef enum {
    GUI_TASKBAR_POS_TOP,
    GUI_TASKBAR_POS_BOTTOM,
    GUI_TASKBAR_POS_LEFT,
    GUI_TASKBAR_POS_RIGHT
} gui_taskbar_position_t;

void gui_taskbar_set_position(gui_taskbar_position_t position);

#define GUI_TERMINAL_ALPHA 217  

#define GUI_WORKSPACES    9
#define GUI_CH_ROSE_L     0x01
#define GUI_CH_ROSE_R     0x02
#define GUI_ROSE_STR      "\x01\x02"

#define GUI_CH_BOX_TL     0x03        /* ┌ */
#define GUI_CH_BOX_H      0x04        /* ─ */
#define GUI_CH_BOX_BL     0x05        /* └ */
#define GUI_BOX_TL_STR    "\x03"
#define GUI_BOX_H_STR     "\x04"
#define GUI_BOX_BL_STR    "\x05"

#define GUI_CH_FLAGS_UA 0x81
#define GUI_CH_FLAGS_SH 0x82

enum {
    GUI_KEY_BACKSPACE = 0x100,
    GUI_KEY_ENTER,
    GUI_KEY_TAB,
    GUI_KEY_ESC,
    GUI_KEY_F4,
    GUI_KEY_UP,
    GUI_KEY_DOWN,
    GUI_KEY_LEFT,
    GUI_KEY_RIGHT,
    GUI_KEY_HOME,
    GUI_KEY_END,
    GUI_KEY_DELETE,
    GUI_KEY_PGUP,
    GUI_KEY_PGDN,
    GUI_KEY_SUPER       
};

typedef struct gui_window gui_window_t;

typedef struct {
    int     code;    
    uint8_t ctrl;
    uint8_t alt;
    uint8_t shift;
} gui_key_t;

typedef void (*gui_click_fn)(void *ctx);
typedef struct {
    void (*paint)(gui_window_t *win, int cx, int cy, int cw, int ch, void *ctx);
    void (*resize)(gui_window_t *win, int cw, int ch, void *ctx);
    void (*key)(gui_window_t *win, const gui_key_t *k, void *ctx);
    void (*click)(gui_window_t *win, int x, int y, void *ctx);
    void (*wheel)(gui_window_t *win, int delta, void *ctx);
    void (*close)(gui_window_t *win, void *ctx);
    int  (*can_close)(gui_window_t *win, void *ctx);
    void (*drag)(gui_window_t *win, int x, int y, void *ctx);
    void (*release)(gui_window_t *win, int x, int y, void *ctx);
    void (*tick)(gui_window_t *win, void *ctx);      /* called every frame for each open window */
    int  opaque;                                     /* 1: paint() сама заливає всю клієнтську область — gui не фарбує її наперед */
} gui_ops_t;

int  gui_init(void);
void gui_frame(void);                
void gui_run(void);                  
void gui_quit(void);
void gui_set_launcher(void (*fn)(void));   

#define GUI_MENU_MAX 8
int  gui_menu_add(const char *label, void (*fn)(void));   /* індекс або -1 */
enum { GUI_ICON_APP = 0, GUI_ICON_TERMINAL, GUI_ICON_EDITOR, GUI_ICON_CALC, GUI_ICON_POWER, GUI_ICON_PAINT, GUI_ICON_FOLDER };
int  gui_menu_add_ex(const char *label, int icon, void (*fn)(void));

int  gui_set_wallpaper_bmp(const uint8_t *data, uint32_t size);

void gui_invalidate_rect(int x, int y, int w, int h);
void gui_invalidate_all(void);

gui_window_t *gui_window_create(int x, int y, int w, int h, const char *title);
void gui_window_close(gui_window_t *win);
void gui_window_request_close(gui_window_t *win);  

void gui_window_focus(gui_window_t *win);
void gui_window_minimize(gui_window_t *win);
void gui_window_move(gui_window_t *win, int x, int y);        
void gui_window_resize(gui_window_t *win, int w, int h);      
void gui_window_toggle_maximize(gui_window_t *win);
void gui_window_set_resizable(gui_window_t *win, int resizable);
void gui_window_set_icon(gui_window_t *win, int icon);      
void gui_window_set_ops(gui_window_t *win, const gui_ops_t *ops, void *ctx);

void gui_window_set_floating(gui_window_t *win, int floating);
void gui_window_toggle_floating(gui_window_t *win);

void gui_workspace_switch(int ws);
void gui_workspace_step(int dir);     
int  gui_workspace_current(void);
void gui_window_move_to_workspace(gui_window_t *win, int ws);

void gui_window_set_alpha(gui_window_t *win, int alpha);

void gui_window_invalidate(gui_window_t *win);
void gui_window_invalidate_client(gui_window_t *win);
void gui_window_invalidate_title(gui_window_t *win);

void gui_window_client(const gui_window_t *win, int *x, int *y, int *cw, int *ch);

/* Інформація про відкриті вікна (для команди `tasks`) */
typedef struct {
    int         id;          /* слот у пулі вікон */
    const char *title;
    int         ws;          /* робочий стіл 1..9 */
    int         minimized;
    int         floating;
    int         focused;
} gui_win_info_t;
int  gui_window_count(void);
int  gui_window_info(int slot, gui_win_info_t *out);   /* 1, якщо слот зайнятий */

gui_window_t *gui_terminal_open(void);
gui_window_t *gui_editor_open(const char *filename);
gui_window_t *gui_calc_open(void);
gui_window_t *gui_explorer_open(void);
gui_window_t *gui_image_open(const char *path);
gui_window_t *gui_browser_open(const char *url);   /* NULL or "" -> about:home */  
gui_window_t *gui_settings_open(void);   /* теми і прозорість (settings.c) */

int gui_add_label(gui_window_t *win, int x, int y, const char *text, uint32_t color);
int gui_add_button(gui_window_t *win, int x, int y, int w, int h, const char *text,
                   gui_click_fn fn, void *ctx);


void gui_draw_rect(int x, int y, int w, int h, uint32_t color);
void gui_draw_char(int x, int y, char ch, uint32_t color);
void gui_draw_text(int x, int y, const char *s, uint32_t color);
void gui_draw_rrect(int x, int y, int w, int h, uint32_t color);               
void gui_draw_char_scaled(int x, int y, char ch, uint32_t color, int scale); 

/* Шрифти (id з kernel/fonts/fonts.h: FONT_SMALL, FONT_BOLD, FONT_LARGE ...) */
void gui_draw_text_font(int x, int y, const char *s, uint32_t color, int font_id);
void gui_draw_char_font(int x, int y, char ch, uint32_t color, int font_id);
void gui_draw_char_font_scaled(int x, int y, char ch, uint32_t color,
                               int font_id, int w, int h);
int  gui_text_width_font(const char *s, int font_id);
void gui_font_set_ui(int id);
int  gui_font_get_ui(void);
int  gui_font_w(int id);
int  gui_font_h(int id);
void gui_get_clip(int *x, int *y, int *w, int *h);
void gui_bench(char *out, int n);   /* терміналові команда gfxbench: вартість кадру в мс */
void gui_draw_image(int x, int y, int w, int h, const uint32_t *src, int sw, int sh);

int gui_set_wallpaper_png(const uint8_t*, uint32_t);  int gui_set_wallpaper(const uint8_t*, uint32_t);

/* Роздільність екрана (працює, якщо драйвер BGA активний: VirtualBox VBoxVGA / QEMU std VGA) */
int  gui_resolution_count(void);                       /* скільки режимів зараз доступні */
int  gui_resolution_get(int i, int *w, int *h);        /* i-тий доступний режим; 1 — ок */
void gui_get_resolution(int *w, int *h);               /* поточна */
void gui_request_resolution(int w, int h);             /* застосується на початку наступного кадру */

#ifdef __cplusplus
}
#endif

#endif