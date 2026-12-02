/* Bochs VBE (DISPI) video driver for QEMU std VGA and VirtualBox VBoxVGA/VBoxSVGA. */
#include <stdint.h>
#include "../../../headers/PCI.h"
#include "../../../headers/framebuffer.h"
#include "../../../headers/bootmod.h"
#include "../../../headers/bga.h"

#define DISPI_INDEX   0x01CE
#define DISPI_DATA    0x01CF
#define R_ID          0
#define R_XRES        1
#define R_YRES        2
#define R_BPP         3
#define R_ENABLE      4
#define R_VRAM_64K    0x0A
#define EN_ON         0x01
#define EN_LFB        0x40
#define GUI_MAX_W     1920u   /* system/GUI/gui.c: GUI_MAX_W / GUI_MAX_H */
#define GUI_MAX_H     1080u

static const char *name;
enum { ST_NONE, ST_SET, ST_ALREADY, ST_NOADAPTER, ST_VMSVGA, ST_NOBGA, ST_BAR, ST_NOVRAM, ST_REFUSED };
static int st = ST_NONE;
static uint32_t seen_v, seen_d;            /* first PCI display adapter found, for the report */
static uint32_t set_w, set_h;
static uint32_t g_vram, g_bar;
/* діагностика для bga_report, коли адаптер відмовляє */
static uint32_t dbg_reg, dbg_vram, dbg_bsz, dbg_tries, dbg_w, dbg_h, dbg_rx, dbg_ry, dbg_rb, dbg_en;             /* filled in bga_init, used by bga_set_mode / bga_mode_ok */

static inline void p_outw(uint16_t port, uint16_t v) { __asm__ volatile ("outw %0, %1" : : "a"(v), "Nd"(port)); }
static inline uint16_t p_inw(uint16_t port) { uint16_t r; __asm__ volatile ("inw %1, %0" : "=a"(r) : "Nd"(port)); return r; }
static uint16_t rd(uint16_t i) { p_outw(DISPI_INDEX, i); return p_inw(DISPI_DATA); }
static void wr(uint16_t i, uint16_t v) { p_outw(DISPI_INDEX, i); p_outw(DISPI_DATA, v); }

static int find_adapter(pci_device_t *out) {
    for (int i = 0; i < 8; i++) {
        pci_device_t d;
        if (!pci_find_class_n(0x03, 0x00, 0x00, i, &d)) break;
        if (!seen_v) { seen_v = d.vendor_id; seen_d = d.device_id; }
        if (d.vendor_id == 0x1234 && d.device_id == 0x1111) { name = "QEMU/Bochs VGA"; *out = d; return 1; }
        if (d.vendor_id == 0x80EE && d.device_id == 0xBEEF) { name = "VirtualBox VGA"; *out = d; return 1; }
    }
    return 0;
}

/* BAR0 size = upper bound for video memory (decoding is switched off while probing). */
static uint32_t bar0_size(const pci_device_t *d) {
    uint16_t cmd = pci_config_read16(d->bus, d->slot, d->func, 0x04);
    uint32_t old = pci_config_read32(d->bus, d->slot, d->func, 0x10);
    pci_config_write16(d->bus, d->slot, d->func, 0x04, cmd & ~0x3u);
    pci_config_write32(d->bus, d->slot, d->func, 0x10, 0xFFFFFFFFu);
    uint32_t m = pci_config_read32(d->bus, d->slot, d->func, 0x10) & ~0xFu;
    pci_config_write32(d->bus, d->slot, d->func, 0x10, old);
    pci_config_write16(d->bus, d->slot, d->func, 0x04, cmd);
    return m ? (~m + 1u) : 0;
}

static int try_mode(uint32_t w, uint32_t h) {
    wr(R_ENABLE, 0);
    wr(R_XRES, (uint16_t)w);
    wr(R_YRES, (uint16_t)h);
    wr(R_BPP, 32);
    wr(R_ENABLE, EN_ON | EN_LFB);
    dbg_w = w; dbg_h = h;
    dbg_rx = rd(R_XRES); dbg_ry = rd(R_YRES); dbg_rb = rd(R_BPP); dbg_en = rd(R_ENABLE);
    return dbg_rx == w && dbg_ry == h && dbg_rb == 32;
}

static int parse_res(uint32_t *w, uint32_t *h) {
    const char *c = bootmod_cmdline();
    if (!c) return 0;
    while (*c) {
        while (*c == ' ') c++;
        if (c[0] == 'r' && c[1] == 'e' && c[2] == 's' && c[3] == '=') {
            const char *p = c + 4; uint32_t a = 0, b = 0;
            while (*p >= '0' && *p <= '9') a = a * 10 + (uint32_t)(*p++ - '0');
            if (*p != 'x' && *p != 'X') return 0;
            p++;
            while (*p >= '0' && *p <= '9') b = b * 10 + (uint32_t)(*p++ - '0');
            if (a >= 640 && b >= 480) { *w = a; *h = b; return 1; }
            return 0;
        }
        while (*c && *c != ' ') c++;
    }
    return 0;
}

int bga_init(void) {
    pci_device_t d;
    if (!find_adapter(&d)) { name = 0; st = (seen_v == 0x15AD && seen_d == 0x0405) ? ST_VMSVGA : ST_NOADAPTER; return 0; }
    uint16_t id = rd(R_ID);
    if (id < 0xB0C0 || id > 0xB0CF) { st = ST_NOBGA; return 0; }   /* not a Bochs-VBE-compatible device */
    uint32_t bar = pci_config_read32(d.bus, d.slot, d.func, 0x10);
    if ((bar & 1) || (bar & 6) == 4) { st = ST_BAR; return 0; }    /* need a 32-bit memory BAR */
    uint16_t cmd = pci_config_read16(d.bus, d.slot, d.func, 0x04);
    pci_config_write16(d.bus, d.slot, d.func, 0x04, cmd | 0x3);

    dbg_reg = rd(R_VRAM_64K);
    uint32_t vram = dbg_reg * 65536u;
    uint32_t bsz = bar0_size(&d);
    /* Регістр 0x0A у VirtualBox може віддавати нісенітницю. Поточний режим уже влазить у відеопам'ять,
     * тож значення менше за його розмір вважаємо хибним і беремо розмір BAR0. */
    uint32_t cur_need = framebuffer_width * framebuffer_height * 4u;
    if (!vram || vram < cur_need || (bsz && vram > bsz)) vram = bsz;
    if (!vram) { st = ST_NOVRAM; return 0; }

    g_vram = vram;
    dbg_vram = vram; dbg_bsz = bsz;
    g_bar  = bar;

    static const uint16_t list[][2] = { {1920,1080}, {1600,900}, {1366,768}, {1280,720}, {1024,768} };
    uint32_t want_w = GUI_MAX_W, want_h = GUI_MAX_H;
    int user = parse_res(&want_w, &want_h);
    if (user && (want_w > GUI_MAX_W || want_h > GUI_MAX_H)) { want_w = GUI_MAX_W; want_h = GUI_MAX_H; }

    uint32_t old_w = framebuffer_width, old_h = framebuffer_height;
    uint32_t cw = want_w, ch = want_h;
    int idx = 0;
    for (;;) {
        if (cw * ch * 4u <= vram) {
            if (cw == old_w && ch == old_h && framebuffer_bpp == 32) { st = ST_ALREADY; set_w = cw; set_h = ch; return 0; }   /* already right */
            dbg_tries++;
            if (try_mode(cw, ch)) {
                framebuffer_addr = bar & ~0xFu;
                framebuffer_width = cw; framebuffer_height = ch;
                framebuffer_pitch = cw * 4u; framebuffer_bpp = 32;
                st = ST_SET; set_w = cw; set_h = ch;
                return 1;
            }
        }
        /* step down: first the fixed list below the wanted size (by area), then give up */
        while (idx < 5 && (uint32_t)list[idx][0] * (uint32_t)list[idx][1] >= cw * ch) idx++;
        if (idx >= 5) break;
        cw = list[idx][0]; ch = list[idx][1]; idx++;
    }
    if (old_w && old_h) try_mode(old_w, old_h);            /* put the original mode back */
    st = ST_REFUSED;
    return 0;
}

/* Can this mode be set at runtime? (for building the resolution menu) */
int bga_mode_ok(uint32_t w, uint32_t h) {
    return g_vram && w >= 640 && h >= 480 &&
           w <= GUI_MAX_W && h <= GUI_MAX_H &&
           w * h * 4u <= g_vram;
}

/* Change the mode after bga_init. Returns 1 on success; on failure the old mode is restored.
 * The caller (gui.c) must then reallocate its buffers and redraw. */
int bga_set_mode(uint32_t w, uint32_t h) {
    if (!bga_mode_ok(w, h)) return 0;
    if (w == framebuffer_width && h == framebuffer_height && framebuffer_bpp == 32) return 1;

    uint32_t ow = framebuffer_width, oh = framebuffer_height;
    if (!try_mode(w, h)) {
        if (ow && oh) try_mode(ow, oh);
        return 0;
    }
    framebuffer_addr   = g_bar & ~0xFu;
    framebuffer_width  = w;
    framebuffer_height = h;
    framebuffer_pitch  = w * 4u;
    framebuffer_bpp    = 32;
    set_w = w; set_h = h;
    st = ST_SET;
    return 1;
}

const char *bga_name(void) { return name; }

static char rep_buf[200];
static int rc(int n, const char *s) { while (*s && n < 199) rep_buf[n++] = *s++; rep_buf[n] = 0; return n; }
static int rdec(int n, uint32_t v) { char t[12]; int k = 0; if (!v) t[k++] = '0'; while (v) { t[k++] = (char)('0' + v % 10); v /= 10; } while (k) { if (n < 199) rep_buf[n++] = t[--k]; } rep_buf[n] = 0; return n; }
static int rhex(int n, uint32_t v) { static const char H[] = "0123456789abcdef"; for (int i = 12; i >= 0; i -= 4) if (n < 199) rep_buf[n++] = H[(v >> i) & 15]; rep_buf[n] = 0; return n; }

const char *bga_report(void) {
    int n = rc(0, "Display ");
    n = rdec(n, framebuffer_width); n = rc(n, "x"); n = rdec(n, framebuffer_height); n = rc(n, " "); n = rdec(n, framebuffer_bpp); n = rc(n, "bpp | ");
    switch (st) {
    case ST_SET:       n = rc(n, name ? name : "VGA"); rc(n, ": mode set by the driver (res= in the GRUB cmdline changes it)"); break;
    case ST_ALREADY:   n = rc(n, name ? name : "VGA"); rc(n, ": already the wanted mode"); break;
    case ST_VMSVGA:    rc(n, "VMSVGA (15ad:0405) is not supported. VirtualBox: Settings > Display > Graphics Controller = VBoxSVGA (or VBoxVGA)"); break;
    case ST_NOADAPTER: n = rc(n, "unknown display adapter, PCI id "); n = rhex(n, seen_v); n = rc(n, ":"); n = rhex(n, seen_d); rc(n, " (needs a VirtualBox VGA or QEMU std VGA)"); break;
    case ST_NOBGA:     rc(n, "adapter has no Bochs VBE registers, cannot change the mode"); break;
    case ST_BAR:       rc(n, "framebuffer BAR is not a 32-bit memory BAR"); break;
    case ST_NOVRAM:    rc(n, "video memory size unknown, mode not changed (give the VM at least 16 MB video memory)"); break;
    case ST_REFUSED:
        n = rc(n, "adapter refused every mode (reg "); n = rdec(n, dbg_reg);
        n = rc(n, "x64K, vram "); n = rdec(n, dbg_vram >> 20);
        n = rc(n, " MB, bar0 "); n = rdec(n, dbg_bsz >> 20);
        n = rc(n, " MB, tried "); n = rdec(n, dbg_tries);
        n = rc(n, "; last asked "); n = rdec(n, dbg_w); n = rc(n, "x"); n = rdec(n, dbg_h);
        n = rc(n, " got "); n = rdec(n, dbg_rx); n = rc(n, "x"); n = rdec(n, dbg_ry); n = rc(n, "x"); n = rdec(n, dbg_rb);
        n = rc(n, " en="); n = rhex(n, dbg_en);
        rc(n, ")");
        break;
    default:           rc(n, "bga driver did not run"); break;
    }
    return rep_buf;
}