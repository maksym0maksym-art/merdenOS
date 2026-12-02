#include "../../../headers/mouse.h"
#include "../../../headers/head_mouse.h"
#include "../../../headers/touchpad.h"
#include "../../../headers/pci_dump.h"
#include "../../../headers/xhci_hid.h"
#include "../../../headers/framebuffer.h"
#include "../../../../standarts_lib/stdio.h"
#include "../../../headers/klog.h"
#include "../../../headers/i2c_dw.h"     /* i2c_now(), i2c_cycles_per_ms() — той самий таймер, що й в анімаціях GUI */

static mouse_state_t    st;
static mouse_backend_t  backend = MOUSE_BACKEND_NONE;
static hid_mouse_t      usb;
static int32_t          bound_w, bound_h;
static int              xmice;          /* USB-миші через xHCI (працюють поруч з основним backend) */
static int              xhci_scanned;   /* xHCI скануємо один раз: скан скидає контролер і псує змонтовані флешки */

#define CUR_MAX 128

/* ================================================================ */
/*  Годинник                                                         */
/* ================================================================ */
/* Shake-анімація й детектор тряски рахують час у мілісекундах.
 * Визначте у себе   uint32_t mouse_now_ms(void)   (таймер/PIT/HPET/LAPIC) — і воно підхопиться
 * автоматично (weak-символ). Якщо не визначите, використовується лічильник викликів mouse_poll()
 * (≈1 тік = 1 "мс" при опитуванні ~1 кГц), анімація тоді піде швидше/повільніше залежно від частоти циклу. */
extern uint32_t mouse_now_ms(void) __attribute__((weak));
/* Фолбек: i2c_now() (лічильник тактів) / i2c_cycles_per_ms(). Щоб не ділити 64-біт на 32-бітному
 * ядрі, обидва значення спільно зсуваються так, щоб дільник влазив у 16 біт. */
static uint32_t now_ms(void) {
    if (mouse_now_ms) return mouse_now_ms();
    uint32_t c = i2c_cycles_per_ms();
    if (!c) c = 2000000u;
    int sh = 0;
    while (c > 0xFFFFu) { c >>= 1; sh++; }
    return (uint32_t)(i2c_now() >> sh) / c;
}

/* ================================================================ */
/*  Параметри курсора і "shake to find"                              */
/* ================================================================ */
#define SC_BASE        100      /* звичайний розмір, % (100 = ~13x20 px, як оригінальна стрілка Win11) */
#define SC_MAX         450      /* розмір при тряcінні, % (4.5x від звичайного) */
#define SC_STEP        5        /* крок кешування розміру, % */

#define SHAKE_MIN_AMP  18       /* мін. хід назад від крайньої точки, px (менше = чутливіше) */
#define SHAKE_REVS     3        /* скільки розворотів досить для тряски (менше = легше спрацьовує) */
#define SHAKE_WINDOW   700      /* ...за скільки мс */
#define SHAKE_HOLD     500      /* скільки мс тримати великий курсор після останнього розвороту */
#define SCALE_UP_X10   10       /* швидкість росту:   0.1% за мс  (10 = 1%/мс  => ~0.3 с до максимуму) */
#define SCALE_DOWN_X10 4        /* швидкість спаду:   0.1% за мс  (4  = 0.4%/мс => ~0.75 с назад) */

/* ================================================================ */
/*  Генератор курсора Windows 11 (біла стрілка + тонка чорна обводка) */
/* ================================================================ */
/* Майстер-спрайт малюється один раз у розмірі SC_MAX із суперсемплінгом 4x4, а потім для будь-якого
 * розміру ужимається box-фільтром (з урахуванням альфи). Тому збільшення при тряcінні — чітке,
 * без перемальовування полігона кожен кадр. Тільки цілі числа: без float/SSE і без 64-бітного ділення. */
#define WIN_N   7
#define M_PAD   48              /* відступ під обводку у майстері: 3 px (в одиницях 1/16 px) */
#define M_HW    27              /* півтовщина обводки у майстері (1/16 px): ~1 px при SC_BASE */

/* вершини стрілки, одиниці 1/16 px при 100% */
static const int win_base[WIN_N][2] = {
    {0, 0}, {0, 264}, {61, 206}, {102, 304}, {142, 286}, {102, 192}, {184, 192}
};

static uint32_t master[CUR_MAX * CUR_MAX];      /* ARGB, щільно: stride = mw */
static int      mw, mh, master_built;
static int      win_x[WIN_N], win_y[WIN_N];

static uint32_t lvl_px[CUR_MAX * CUR_MAX];      /* поточний розмір, щільно: stride = img_w */

/* чи близько точка до якогось ребра (відстань < M_HW), без ділення */
static int win_near_edge(int x, int y) {
    const int64_t hw2 = (int64_t)M_HW * M_HW;
    for (int i = 0; i < WIN_N; i++) {
        int j = (i + 1) % WIN_N;
        int64_t dx = win_x[j] - win_x[i], dy = win_y[j] - win_y[i];
        int64_t wx = x - win_x[i],        wy = y - win_y[i];
        int64_t dot  = wx * dx + wy * dy;
        int64_t len2 = dx * dx + dy * dy;
        if (dot <= 0) {
            if (wx * wx + wy * wy < hw2) return 1;
        } else if (dot >= len2) {
            int64_t ex = x - win_x[j], ey = y - win_y[j];
            if (ex * ex + ey * ey < hw2) return 1;
        } else {
            int64_t cr = wx * dy - wy * dx;
            if (cr * cr < hw2 * len2) return 1;
        }
    }
    return 0;
}

/* точка всередині полігона (even-odd), без ділення */
static int win_inside(int x, int y) {
    int in = 0;
    for (int i = 0; i < WIN_N; i++) {
        int j = (i + 1) % WIN_N;
        int yi = win_y[i], yj = win_y[j];
        if ((yi > y) == (yj > y)) continue;
        int64_t lhs = (int64_t)(x - win_x[i]) * (yj - yi);
        int64_t rhs = (int64_t)(win_x[j] - win_x[i]) * (y - yi);
        if ((yj - yi > 0) ? (lhs < rhs) : (lhs > rhs)) in = !in;
    }
    return in;
}

static void master_build(void) {
    if (master_built) return;
    int max_x = 0, max_y = 0;
    for (int i = 0; i < WIN_N; i++) {
        win_x[i] = win_base[i][0] * SC_MAX / 100 + M_PAD;
        win_y[i] = win_base[i][1] * SC_MAX / 100 + M_PAD;
        if (win_x[i] > max_x) max_x = win_x[i];
        if (win_y[i] > max_y) max_y = win_y[i];
    }
    mw = (max_x + M_PAD + 15) / 16 + 1;
    mh = (max_y + M_PAD + 15) / 16 + 1;
    if (mw > CUR_MAX) mw = CUR_MAX;
    if (mh > CUR_MAX) mh = CUR_MAX;

    for (int y = 0; y < mh; y++) {
        for (int x = 0; x < mw; x++) {
            int nb = 0, nw = 0;
            for (int sy = 0; sy < 4; sy++) {
                for (int sx = 0; sx < 4; sx++) {
                    int px = x * 16 + sx * 4 + 2, py = y * 16 + sy * 4 + 2;
                    if (win_near_edge(px, py))   nb++;      /* чорна обводка */
                    else if (win_inside(px, py)) nw++;      /* біле тіло */
                }
            }
            uint32_t out = 0;
            if (nb + nw) {
                uint32_t a = (uint32_t)(nb + nw) * 255 / 16;
                uint32_t g = (uint32_t)nw * 255 / (uint32_t)(nb + nw);
                out = (a << 24) | (g << 16) | (g << 8) | g;
            }
            master[y * mw + x] = out;
        }
    }
    master_built = 1;
}

/* поточна картинка */
static const uint32_t *img_px;
static int img_w, img_h, img_hx, img_hy;
static int img_lvl;             /* який розмір (%) зараз у lvl_px */
static int img_dirty;           /* картинка змінилась, треба перемалювати навіть без руху */
static int using_default;       /* 1 = стандартний курсор (його можна збільшувати) */

/* Ужимає майстер до розміру s% (s <= SC_MAX): усереднення за площею, альфа-зважене */
static void build_level(int s) {
    master_build();
    if (s < 20) s = 20;
    if (s > SC_MAX) s = SC_MAX;

    int dw = mw * s / SC_MAX, dh = mh * s / SC_MAX;
    if (dw < 1) dw = 1;
    if (dh < 1) dh = 1;
    if (dw > CUR_MAX) dw = CUR_MAX;
    if (dh > CUR_MAX) dh = CUR_MAX;

    for (int y = 0; y < dh; y++) {
        int y0 = y * mh / dh, y1 = (y + 1) * mh / dh;
        if (y1 <= y0) y1 = y0 + 1;
        if (y1 > mh) y1 = mh;
        for (int x = 0; x < dw; x++) {
            int x0 = x * mw / dw, x1 = (x + 1) * mw / dw;
            if (x1 <= x0) x1 = x0 + 1;
            if (x1 > mw) x1 = mw;

            uint32_t sum_a = 0, sum_ga = 0, n = 0;
            for (int j = y0; j < y1; j++) {
                for (int i = x0; i < x1; i++) {
                    uint32_t p = master[j * mw + i];
                    uint32_t a = p >> 24;
                    sum_a  += a;
                    sum_ga += a * (p & 0xFF);
                    n++;
                }
            }
            uint32_t out = 0;
            if (sum_a) {
                uint32_t a = sum_a / n;
                uint32_t g = sum_ga / sum_a;
                out = (a << 24) | (g << 16) | (g << 8) | g;
            }
            lvl_px[y * dw + x] = out;
        }
    }
    img_px  = lvl_px;
    img_w   = dw;
    img_h   = dh;
    img_hx  = ((M_PAD / 16) * s + SC_MAX / 2) / SC_MAX;     /* кінчик стрілки (з округленням): 1 px при 100-150%, 3 px при 450% */
    img_hy  = img_hx;
    img_lvl = s;
}

/* ================================================================ */
/*  Малювання курсора                                                */
/* ================================================================ */
static uint32_t cur_under[CUR_MAX * CUR_MAX];   /* що було під курсором (для відновлення) */
static uint32_t new_under[CUR_MAX * CUR_MAX];   /* тимчасовий буфер для наступного положення */
static int32_t  cur_x, cur_y;                   /* лівий верхній кут намальованого спрайта */
static int      cur_w, cur_h;                   /* його розмір на момент малювання */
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
    using_default = 1;
    build_level(img_lvl ? img_lvl : SC_BASE);
}

/* Джерело "чистої сцени" (backbuffer GUI). Якщо задане — "що під курсором" беремо звідти, а не читаємо
 * відеопам'ять: читання з VRAM (UC/WC) у десятки разів повільніше за запис. */
static const uint32_t *back_src;
static int             back_stride;

void mouse_cursor_set_backing(const uint32_t *src, int stride) {
    back_src = src;
    back_stride = stride;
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

/* "Чистий" піксель сцени у точці (x,y): із backbuffer, або зі старого збереженого under,
 * або (якщо цей піксель не був під курсором) прямо з відеопам'яті. */
static uint32_t under_at(int32_t x, int32_t y) {
    if (back_src)
        return back_src[(uint32_t)y * (uint32_t)back_stride + (uint32_t)x];
    int32_t ox = x - cur_x, oy = y - cur_y;
    if (cur_visible && ox >= 0 && oy >= 0 && ox < cur_w && oy < cur_h)
        return cur_under[oy * CUR_MAX + ox];
    return *fb_px(x, y);
}

/* Перше малювання (курсор перед цим не був видимий) */
static void cursor_save_and_draw(void) {
    cur_x = st.x - img_hx;
    cur_y = st.y - img_hy;
    cur_w = img_w;
    cur_h = img_h;
    for (int j = 0; j < cur_h; j++) {
        for (int i = 0; i < cur_w; i++) {
            if (!in_fb(cur_x + i, cur_y + j)) continue;
            uint32_t under = under_at(cur_x + i, cur_y + j);   /* cur_visible == 0 => без старого буфера */
            cur_under[j * CUR_MAX + i] = under;
            *fb_px(cur_x + i, cur_y + j) = blend(img_px[j * img_w + i], under);
        }
    }
    img_dirty = 0;
}

static void cursor_restore(void) {
    for (int j = 0; j < cur_h; j++) {
        for (int i = 0; i < cur_w; i++) {
            int32_t x = cur_x + i, y = cur_y + j;
            if (!in_fb(x, y)) continue;
            *fb_px(x, y) = back_src
                ? back_src[(uint32_t)y * (uint32_t)back_stride + (uint32_t)x]
                : cur_under[j * CUR_MAX + i];
        }
    }
}

/* Переміщення / зміна розміру БЕЗ мерехтіння.
 * Стара схема "стерти все -> намалювати все" на перекритті двічі писала ті самі пікселі у VRAM,
 * і між двома записами монітор міг показати стерту (без курсора) картинку.
 * Тут кожен піксель пишеться рівно один раз:
 *   - пікселі старого прямокутника, які новий НЕ перекриває — відновлюються;
 *   - усі пікселі нового прямокутника — одразу пишуться як (сцена + спрайт). */
static void cursor_update(void) {
    int32_t nx = st.x - img_hx, ny = st.y - img_hy;
    int nw = img_w, nh = img_h;
    if (!img_dirty && nx == cur_x && ny == cur_y && nw == cur_w && nh == cur_h) return;
    img_dirty = 0;

    /* 1. "що під новим курсором" (читаємо до будь-якого запису у VRAM) */
    for (int j = 0; j < nh; j++)
        for (int i = 0; i < nw; i++)
            if (in_fb(nx + i, ny + j))
                new_under[j * CUR_MAX + i] = under_at(nx + i, ny + j);

    /* 2. відновити тільки ті пікселі старого, які нове положення не закриває */
    for (int j = 0; j < cur_h; j++) {
        for (int i = 0; i < cur_w; i++) {
            int32_t x = cur_x + i, y = cur_y + j;
            if (!in_fb(x, y)) continue;
            if (x >= nx && x < nx + nw && y >= ny && y < ny + nh) continue;
            *fb_px(x, y) = back_src
                ? back_src[(uint32_t)y * (uint32_t)back_stride + (uint32_t)x]
                : cur_under[j * CUR_MAX + i];
        }
    }

    /* 3. намалювати новий: сцена + спрайт одним записом */
    for (int j = 0; j < nh; j++)
        for (int i = 0; i < nw; i++)
            if (in_fb(nx + i, ny + j))
                *fb_px(nx + i, ny + j) = blend(img_px[j * nw + i], new_under[j * CUR_MAX + i]);

    /* 4. запам'ятати */
    for (int j = 0; j < nh; j++)
        for (int i = 0; i < nw; i++)
            cur_under[j * CUR_MAX + i] = new_under[j * CUR_MAX + i];
    cur_x = nx; cur_y = ny; cur_w = nw; cur_h = nh;
}

void mouse_cursor_set_image(const uint32_t *argb, int w, int h, int hot_x, int hot_y) {
    if (!argb || w < 1 || h < 1 || w > CUR_MAX || h > CUR_MAX) {
        use_default_image();
    } else {
        if (hot_x < 0) hot_x = 0;
        if (hot_y < 0) hot_y = 0;
        if (hot_x >= w) hot_x = w - 1;
        if (hot_y >= h) hot_y = h - 1;
        using_default = 0;              /* чужу картинку не збільшуємо */
        img_px = argb; img_w = w; img_h = h; img_hx = hot_x; img_hy = hot_y;
    }
    img_dirty = 1;
    if (cur_visible) cursor_update();   /* без hide/show => без блимання при зміні вигляду */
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
    cursor_update();
}

/* ================================================================ */
/*  Shake to find (як у KDE)                                         */
/* ================================================================ */
/* Детектор: рахуємо розвороти напрямку руху по X і Y. Розворот = рух назад від крайньої точки
 * хоча б на SHAKE_MIN_AMP px. Якщо SHAKE_REVS розворотів вклалось у SHAKE_WINDOW мс — "трясе":
 * курсор плавно росте до SC_MAX і тримається SHAKE_HOLD мс після останнього розвороту. */
typedef struct { int dir; int32_t pos, ext; } shake_axis_t;

static shake_axis_t ax_x, ax_y;
static uint32_t     rev_t[SHAKE_REVS];
static int          rev_n, rev_i;
static int          shake_active;
static uint32_t     shake_until;
static uint32_t     cur_now, last_anim_t;
static int          scale_x10 = SC_BASE * 10;     /* поточний розмір у 0.1% */

static void shake_reversal(void) {
    rev_t[rev_i] = cur_now;
    rev_i = (rev_i + 1) % SHAKE_REVS;
    if (rev_n < SHAKE_REVS) rev_n++;
    if (rev_n == SHAKE_REVS) {
        uint32_t oldest = rev_t[rev_i];           /* після інкременту rev_i вказує на найстаріший */
        if (cur_now - oldest <= SHAKE_WINDOW) {
            if (!shake_active) klog_ok("input: shake detected");
            shake_active = 1;
            shake_until  = cur_now + SHAKE_HOLD;
        }
    }
}

static void shake_axis_feed(shake_axis_t *a, int d) {
    a->pos += d;
    if (a->dir == 0) {
        if (d) { a->dir = d > 0 ? 1 : -1; a->ext = a->pos; }
        return;
    }
    if ((a->pos - a->ext) * a->dir > 0) { a->ext = a->pos; return; }   /* рух далі в тому ж напрямку */
    if ((a->ext - a->pos) * a->dir >= SHAKE_MIN_AMP) {                 /* відкотились достатньо: розворот */
        a->dir = -a->dir;
        a->ext = a->pos;
        shake_reversal();
    }
}

static void shake_feed(int dx, int dy) {
    if (dx) shake_axis_feed(&ax_x, dx);
    if (dy) shake_axis_feed(&ax_y, dy);
}

/* плавна зміна розміру; повертає 1, якщо спрайт треба перемалювати */
static int shake_animate(uint32_t now) {
    int dt = (int)(now - last_anim_t);
    last_anim_t = now;
    if (dt > 50) dt = 50;
    if (dt < 0)  dt = 0;
    if (!using_default) return 0;

    if (shake_active && (int32_t)(shake_until - now) <= 0) shake_active = 0;
    int target = shake_active ? SC_MAX * 10 : SC_BASE * 10;

    if (scale_x10 < target) {
        scale_x10 += dt * SCALE_UP_X10;
        if (scale_x10 > target) scale_x10 = target;
    } else if (scale_x10 > target) {
        scale_x10 -= dt * SCALE_DOWN_X10;
        if (scale_x10 < target) scale_x10 = target;
    }

    int lvl = (scale_x10 / 10 / SC_STEP) * SC_STEP;
    if (lvl < SC_BASE) lvl = SC_BASE;
    if (lvl == img_lvl) return 0;
    build_level(lvl);
    img_dirty = 1;
    return 1;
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
    shake_feed(dx, dy);

    buttons &= 0x07;
    st.pressed  |= (uint8_t)(buttons & ~st.buttons);
    st.released |= (uint8_t)(st.buttons & ~buttons);
    st.buttons = buttons;
}

int mouse_init(void) {
    if (backend != MOUSE_BACKEND_NONE) return 1;

    use_default_image();
    klog("cursor: win11 %dx%d, hot %d,%d (shake x%d)", img_w, img_h, img_hx, img_hy, SC_MAX / SC_BASE);

    st.x = st.y = st.dx = st.dy = st.wheel = 0;
    st.buttons = st.pressed = st.released = 0;
    ax_x = (shake_axis_t){0, 0, 0};
    ax_y = (shake_axis_t){0, 0, 0};
    rev_n = rev_i = 0;
    shake_active = 0;
    scale_x10 = SC_BASE * 10;
    last_anim_t = now_ms();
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

    cur_now = now_ms();                             /* один раз за poll: ним користується детектор тряски */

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

    int resized = shake_animate(cur_now);           /* ріст/спад курсора при тряcінні */

    if ((got && (st.x != ox || st.y != oy)) || resized) cursor_follow();
    return got;
}

const mouse_state_t *mouse_get(void) {
    return &st;
}

mouse_backend_t mouse_backend(void) {
    return backend;
}