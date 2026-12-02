/* Платформа MerdenOS для doomgeneric (https://github.com/ozkl/doomgeneric).
 * Кладеться в doomgeneric/doomgeneric/ поруч з рештою .c; збирається `tools/doom/build_doom.sh`.
 * Працює через власні syscall'и ядра MerdenOS: 0x1001 fb_info, 0x1002 fb_blit, 0x1003 key (сирий PS/2 scancode set 1),
 * 0x1004 time_ms. libc для цього не потрібна. */
#include <stdint.h>
#include "doomkeys.h"
#include "doomgeneric.h"

static inline int mos_sys(int n, int a, int b, int c)
{
    int r;
    __asm__ volatile ("int $0x80" : "=a"(r) : "a"(n), "b"(a), "c"(b), "d"(c) : "memory");
    return r;
}

struct mos_blit { uint32_t src, w, h, dx, dy, stride, scale; };

static uint32_t fb_w, fb_h, scale, off_x, off_y;
static int ext_prefix;

void DG_Init(void)
{
    uint32_t info[4] = { 1280, 800, 0, 32 };
    mos_sys(0x1001, (int)info, 0, 0);                    /* заодно вмикає окремий екран і чистить його */
    fb_w = info[0];
    fb_h = info[1];

    scale = fb_w / DOOMGENERIC_RESX;
    if (fb_h / DOOMGENERIC_RESY < scale)
        scale = fb_h / DOOMGENERIC_RESY;
    if (scale < 1) scale = 1;
    if (scale > 4) scale = 4;

    off_x = (fb_w > DOOMGENERIC_RESX * scale) ? (fb_w - DOOMGENERIC_RESX * scale) / 2 : 0;
    off_y = (fb_h > DOOMGENERIC_RESY * scale) ? (fb_h - DOOMGENERIC_RESY * scale) / 2 : 0;
}

void DG_DrawFrame(void)
{
    struct mos_blit b = {
        (uint32_t)DG_ScreenBuffer, DOOMGENERIC_RESX, DOOMGENERIC_RESY,
        off_x, off_y, DOOMGENERIC_RESX * 4, scale
    };
    mos_sys(0x1002, (int)&b, 0, 0);
}

void DG_SleepMs(uint32_t ms)
{
    uint32_t ts[2] = { ms / 1000u, (ms % 1000u) * 1000000u };
    mos_sys(162, (int)ts, 0, 0);                         /* nanosleep */
}

uint32_t DG_GetTicksMs(void)
{
    return (uint32_t)mos_sys(0x1004, 0, 0, 0);
}

void DG_SetWindowTitle(const char *title)
{
    (void)title;
}

/* scancode set 1 (make-код) -> клавіша Doom; 0 = не використовується */
static unsigned char map_key(int code, int ext)
{
    if (ext) {
        switch (code) {
        case 0x48: return KEY_UPARROW;
        case 0x50: return KEY_DOWNARROW;
        case 0x4B: return KEY_LEFTARROW;
        case 0x4D: return KEY_RIGHTARROW;
        case 0x1D: return KEY_FIRE;                      /* правий Ctrl */
        case 0x38: return KEY_RALT;                      /* правий Alt */
        default:   return 0;
        }
    }
    switch (code) {
    case 0x01: return KEY_ESCAPE;
    case 0x1C: return KEY_ENTER;
    case 0x0F: return KEY_TAB;
    case 0x0E: return KEY_BACKSPACE;
    case 0x39: return KEY_USE;                           /* пробіл */
    case 0x1D: return KEY_FIRE;                          /* лівий Ctrl */
    case 0x2A: case 0x36: return KEY_RSHIFT;             /* біг */
    case 0x38: return KEY_RALT;                          /* стрейф-модифікатор */
    case 0x0C: return KEY_MINUS;
    case 0x0D: return KEY_EQUALS;
    case 0x48: return KEY_UPARROW;                       /* numpad без NumLock */
    case 0x50: return KEY_DOWNARROW;
    case 0x4B: return KEY_LEFTARROW;
    case 0x4D: return KEY_RIGHTARROW;
    /* WASD: W/S вперед-назад, A/D стрейф, E - використати */
    case 0x11: return KEY_UPARROW;
    case 0x1F: return KEY_DOWNARROW;
    case 0x1E: return KEY_STRAFE_L;
    case 0x20: return KEY_STRAFE_R;
    case 0x12: return KEY_USE;
    /* y / n у запитах меню */
    case 0x15: return 'y';
    case 0x31: return 'n';
    default: break;
    }
    if (code >= 0x02 && code <= 0x0A) return (unsigned char)('1' + (code - 0x02));   /* 1..9 */
    if (code == 0x0B) return '0';
    if (code >= 0x3B && code <= 0x44) return (unsigned char)(KEY_F1 + (code - 0x3B)); /* F1..F10 */
    if (code == 0x57) return KEY_F11;
    if (code == 0x58) return KEY_F12;
    return 0;
}

int DG_GetKey(int *pressed, unsigned char *doomKey)
{
    for (;;) {
        int b = mos_sys(0x1003, 0, 0, 0);
        if (b < 0)
            return 0;                                    /* подій більше нема */
        if (b == 0xE0) { ext_prefix = 1; continue; }
        if (b == 0xE1) { continue; }                     /* Pause: ігноруємо */

        int is_break = (b & 0x80) != 0;
        unsigned char k = map_key(b & 0x7F, ext_prefix);
        ext_prefix = 0;
        if (!k)
            continue;
        *pressed = !is_break;
        *doomKey = k;
        return 1;
    }
}

int main(int argc, char **argv)
{
    static char *default_argv[] = { "doom", "-iwad", "doom1.wad", 0 };
    if (argc < 2) {
        argc = 3;
        argv = default_argv;
    }
    doomgeneric_Create(argc, argv);
    for (;;)
        doomgeneric_Tick();
    return 0;
}
