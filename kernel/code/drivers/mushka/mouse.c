#include "../../../headers/mouse.h"
#include "../../../headers/head_mouse.h"
#include "../../../headers/touchpad.h"
#include "../../../headers/pci_dump.h"
#include "../../../headers/xhci_hid.h"
#include "../../../headers/framebuffer.h"
#include "../../../../standarts_lib/stdio.h"
#include "../../../headers/klog.h"

static mouse_state_t    st;
static mouse_backend_t  backend = MOUSE_BACKEND_NONE;
static hid_mouse_t      usb;
static int32_t          bound_w, bound_h;
static int              xmice;          /* USB-миші через xHCI (працюють поруч з основним backend) */
static int              xhci_scanned;   /* xHCI скануємо один раз: скан скидає контролер і псує змонтовані флешки */

#define CUR_MAX 64
#define DEF_W   15
#define DEF_H   19
#define DEF_HX  1
#define DEF_HY  1

/* Чорна гостра стрілка без "хвостика" (у стилі Bibata Modern Sharp):
 * чорне тіло + тонка біла обводка, краї згладжені через альфу (ARGB). */
static const uint32_t default_px[DEF_W * DEF_H] = {
    0xCFFFFFFF, 0xD3FFFFFF, 0x10FFFFFF, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0xFFFFFFFF, 0xFF8F8F8F, 0xC3FFFFFF, 0x0CFFFFFF, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0xFFFFFFFF, 0xFF000000, 0xFFA7A7A7, 0xABFFFFFF, 0x04FFFFFF, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0xFFFFFFFF, 0xFF000000, 0xFF040404, 0xFFBBBBBB, 0x93FFFFFF, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0xFFFFFFFF, 0xFF000000, 0xFF000000, 0xFF0C0C0C, 0xFFCBCBCB, 0x7CFFFFFF, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0xFFFFFFFF, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF181818, 0xFFD7D7D7, 0x64FFFFFF, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0xFFFFFFFF, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF282828, 0xFBE7E7E7, 0x50FFFFFF, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0xFFFFFFFF, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF343434, 0xF3F2F2F2, 0x3CFFFFFF, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0xFFFFFFFF, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF444444, 0xEBFBFBFB, 0x28FFFFFF, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0xFFFFFFFF, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF5C5C5C, 0xE3FFFFFF, 0x18FFFFFF, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0xFFFFFFFF, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF747474, 0xD7FFFFFF, 0x0CFFFFFF, 0x00000000, 0x00000000, 0x00000000,
    0xFFFFFFFF, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF8F8F8F, 0xC3FFFFFF, 0x08FFFFFF, 0x00000000, 0x00000000,
    0xFFFFFFFF, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFFABABAB, 0xABFFFFFF, 0x04FFFFFF, 0x00000000,
    0xFFFFFFFF, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF080808, 0xFFD3D3D3, 0x78FFFFFF, 0x00000000,
    0xFFFFFFFF, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF1C1C1C, 0xFFB3B3B3, 0xFFBFBFBF, 0xFFD3D3D3, 0xFFDFDFDF, 0xFFEBEBEB, 0xFFFFFFFF, 0xFFFFFFFF, 0xDFFFFFFF, 0x58FFFFFF, 0x00000000,
    0xFFFFFFFF, 0xFF000000, 0xFF000000, 0xFF303030, 0xFBE7E7E7, 0x7CFFFFFF, 0x40FFFFFF, 0x2CFFFFFF, 0x20FFFFFF, 0x14FFFFFF, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0xFFFFFFFF, 0xFF000000, 0xFF4C4C4C, 0xF3F2F2F2, 0x50FFFFFF, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0xFFFFFFFF, 0xFF6C6C6C, 0xE7FBFBFB, 0x34FFFFFF, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0xCFFFFFFF, 0xD3FFFFFF, 0x20FFFFFF, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
};

/* поточна картинка */
static const uint32_t *img_px;
static int img_w, img_h, img_hx, img_hy;

static uint32_t cur_under[CUR_MAX * CUR_MAX];
static int32_t  cur_x, cur_y;          /* лівий верхній кут намальованого спрайта */
static int      cur_w, cur_h;          /* його розмір на момент малювання */
static int      cur_visible;

static int fb_ok(void) {
    return framebuffer_addr != 0 && framebuffer_bpp == 32;
}

static uint32_t *fb_px(int32_t x, int32_t y) {
    return (uint32_t *)(uintptr_t)framebuffer_addr + (framebuffer_pitch / 4) * (uint32_t)y + (uint32_t)x;
}

static int in_fb(int32_t x, int32_t y) {
    return x >= 0 && y >= 0 && (uint32_t)x < framebuffer_width && (uint32_t)y < framebuffer_height;
}

static void use_default_image(void) {
    img_px = default_px; img_w = DEF_W; img_h = DEF_H; img_hx = DEF_HX; img_hy = DEF_HY;
}

/* Джерело "чистої сцени" (backbuffer GUI). Якщо задане — "що під курсором" беремо звідти, а не читаємо
 * відеопам'ять: читання з VRAM (UC/WC) у десятки разів повільніше за запис і гальмувало кожен рух миші. */
static const uint32_t *back_src;
static int             back_stride;

void mouse_cursor_set_backing(const uint32_t *src, int stride) {
    back_src = src;
    back_stride = stride;
}

static void cursor_restore(void) {
    int x0 = cur_x < 0 ? -cur_x : 0;
    int y0 = cur_y < 0 ? -cur_y : 0;
    int x1 = cur_w, y1 = cur_h;
    if (cur_x + x1 > (int32_t)framebuffer_width)  x1 = (int)framebuffer_width  - cur_x;
    if (cur_y + y1 > (int32_t)framebuffer_height) y1 = (int)framebuffer_height - cur_y;
    for (int j = y0; j < y1; j++) {
        uint32_t *d = fb_px(cur_x + x0, cur_y + j);
        if (back_src) {
            const uint32_t *s = back_src + (uint32_t)(cur_y + j) * (uint32_t)back_stride + (uint32_t)(cur_x + x0);
            for (int i = x0; i < x1; i++) *d++ = *s++;
        } else {
            const uint32_t *s = &cur_under[j * CUR_MAX + x0];
            for (int i = x0; i < x1; i++) *d++ = *s++;
        }
    }
}

static uint32_t blend(uint32_t src, uint32_t dst) {
    uint32_t a = src >> 24;
    if (a == 255) return src & 0xFFFFFF;
    if (a == 0)   return dst;
    uint32_t ia = 255 - a;
    uint32_t r = (((src >> 16) & 255) * a + ((dst >> 16) & 255) * ia + 127) / 255;
    uint32_t g = (((src >> 8)  & 255) * a + ((dst >> 8)  & 255) * ia + 127) / 255;
    uint32_t b = (( src        & 255) * a + ( dst        & 255) * ia + 127) / 255;
    return (r << 16) | (g << 8) | b;
}

static void cursor_save_and_draw(void) {
    cur_x = st.x - img_hx;
    cur_y = st.y - img_hy;
    cur_w = img_w;
    cur_h = img_h;
    for (int j = 0; j < cur_h; j++) {
        for (int i = 0; i < cur_w; i++) {
            if (!in_fb(cur_x + i, cur_y + j)) continue;
            uint32_t *p = fb_px(cur_x + i, cur_y + j);
            uint32_t under = back_src
                ? back_src[(uint32_t)(cur_y + j) * (uint32_t)back_stride + (uint32_t)(cur_x + i)]
                : *p;                                   /* без backbuffer доводиться читати VRAM */
            cur_under[j * CUR_MAX + i] = under;
            uint32_t sp = img_px[j * img_w + i];
            *p = (sp >> 24) == 0 ? under : blend(sp, under);
        }
    }
}

void mouse_cursor_set_image(const uint32_t *argb, int w, int h, int hot_x, int hot_y) {
    int was_visible = cur_visible;
    mouse_cursor_hide();

    if (!argb || w < 1 || h < 1 || w > CUR_MAX || h > CUR_MAX) {
        use_default_image();
    } else {
        if (hot_x < 0) hot_x = 0;
        if (hot_y < 0) hot_y = 0;
        if (hot_x >= w) hot_x = w - 1;
        if (hot_y >= h) hot_y = h - 1;
        img_px = argb; img_w = w; img_h = h; img_hx = hot_x; img_hy = hot_y;
    }
    if (was_visible) mouse_cursor_show();
}

void mouse_cursor_show(void) {
    if (!fb_ok() || cur_visible) return;
    if (!img_px) use_default_image();
    cursor_save_and_draw();
    cur_visible = 1;
}

void mouse_cursor_hide(void) {
    if (!cur_visible) return;
    cursor_restore();
    cur_visible = 0;
}

/* Після того як GUI скопіював у фреймбуфер чисту сцену (без курсора), курсор треба намалювати
 * поверх неї. "Під курсором" беремо з backbuffer (src), а не читаємо повільну відеопам'ять,
 * і не ховаємо курсор перед копіюванням — тому він не мерехтить. */
void mouse_cursor_redraw_from(const uint32_t *src, int src_stride) {
    if (!cur_visible || !fb_ok()) return;
    for (int j = 0; j < cur_h; j++) {
        for (int i = 0; i < cur_w; i++) {
            int32_t x = cur_x + i, y = cur_y + j;
            if (!in_fb(x, y)) continue;
            uint32_t under = src[(uint32_t)y * (uint32_t)src_stride + (uint32_t)x];
            cur_under[j * CUR_MAX + i] = under;
            *fb_px(x, y) = blend(img_px[j * img_w + i], under);
        }
    }
}

int mouse_cursor_visible(void) {
    return cur_visible;
}

int mouse_cursor_bounds(int *x, int *y, int *w, int *h) {
    if (!cur_visible) return 0;
    *x = cur_x; *y = cur_y; *w = cur_w; *h = cur_h;
    return 1;
}

static void cursor_follow(void) {
    if (!cur_visible) return;
    if (cur_x == st.x - img_hx && cur_y == st.y - img_hy) return;
    cursor_restore();
    cursor_save_and_draw();
}

/* ---------------------------------------------------------------- */
/*  Стан                                                             */
/* ---------------------------------------------------------------- */
static int32_t clampi(int32_t v, int32_t lo, int32_t hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

void mouse_set_bounds(int32_t w, int32_t h) {
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    bound_w = w;
    bound_h = h;
    st.x = clampi(st.x, 0, w - 1);
    st.y = clampi(st.y, 0, h - 1);
    if (backend == MOUSE_BACKEND_I2C) tp_set_screen(w, h);
}

void mouse_set_pos(int32_t x, int32_t y) {
    st.x = clampi(x, 0, bound_w - 1);
    st.y = clampi(y, 0, bound_h - 1);
    cursor_follow();
}

static void apply(int dx, int dy, int wheel, uint8_t buttons) {
    st.dx += dx;
    st.dy += dy;
    st.wheel += wheel;
    st.x = clampi(st.x + dx, 0, bound_w - 1);
    st.y = clampi(st.y + dy, 0, bound_h - 1);

    buttons &= 0x07;
    st.pressed  |= (uint8_t)(buttons & ~st.buttons);
    st.released |= (uint8_t)(st.buttons & ~buttons);
    st.buttons = buttons;
}

int mouse_init(void) {
    if (backend != MOUSE_BACKEND_NONE) return 1;

    use_default_image();

    st.x = st.y = st.dx = st.dy = st.wheel = 0;
    st.buttons = st.pressed = st.released = 0;
    mouse_set_bounds((int32_t)framebuffer_width, (int32_t)framebuffer_height);
    mouse_set_pos(bound_w / 2, bound_h / 2);

    if (!xhci_scanned) { xmice = xhci_mouse_init(); xhci_scanned = 1; }   /* сучасні ноутбуки: USB-миша на xHCI (і флешки) */

    if (hid_mouse_init(&usb)) {
        klog_ok("input: USB mouse (UHCI) ready");
        backend = MOUSE_BACKEND_USB;
        return 1;
    }
    if (ps2_mouse_init()) {
        klog_ok("input: PS/2 mouse ready");
        backend = MOUSE_BACKEND_PS2;
        return 1;
    }
    if (tp_init()) {
        tp_set_screen(bound_w, bound_h);
        klog_ok("input: I2C-HID touchpad ready");
        backend = MOUSE_BACKEND_I2C;
        return 1;
    }
    if (xmice) {
        klog_ok("input: USB mouse (xHCI) ready");
        backend = MOUSE_BACKEND_XHCI;
        return 1;
    }
    klog_warn("input: no mouse found (USB UHCI / PS/2 / I2C touchpad)");
    pci_dump_all();
    return 0;
}

int mouse_poll(void) {
    st.dx = st.dy = st.wheel = 0;
    st.pressed = st.released = 0;

    int32_t ox = st.x, oy = st.y;
    int got = 0;

    if (backend == MOUSE_BACKEND_USB) {
        mouse_report_t r;
        for (int i = 0; i < 8 && hid_mouse_poll(&usb, &r); i++) {
            apply(r.dx, r.dy, r.wheel, r.buttons);
            got = 1;
        }
    } else if (backend == MOUSE_BACKEND_I2C) {
        int dx, dy, wheel;
        uint8_t b;
        for (int i = 0; i < 16 && tp_poll(&dx, &dy, &wheel, &b); i++) {
            apply(dx, dy, wheel, b);
            got = 1;
        }
    } else if (backend == MOUSE_BACKEND_PS2) {
        int dx, dy, wheel;
        uint8_t b;
        ps2_mouse_pump();
        while (ps2_mouse_read(&dx, &dy, &wheel, &b)) {
            apply(dx, dy, wheel, b);
            got = 1;
        }
    }

    if (xmice) {                                    /* xHCI-миша: опитуємо завжди, незалежно від backend */
        int dx, dy, wheel;
        uint8_t b;
        for (int i = 0; i < 8 && xhci_mouse_read(&dx, &dy, &wheel, &b); i++) {
            apply(dx, dy, wheel, b);
            got = 1;
        }
    }

    if (got && (st.x != ox || st.y != oy)) cursor_follow();
    return got;
}

const mouse_state_t *mouse_get(void) {
    return &st;
}

mouse_backend_t mouse_backend(void) {
    return backend;
}