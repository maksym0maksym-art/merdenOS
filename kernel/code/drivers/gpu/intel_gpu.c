/*
 * Базова підтримка Intel Graphics (тільки читання, без modeset).
 * Мета одна: справжній vblank для вікон ядра. VGA-порт 0x3DA на реальних Intel (UEFI/GOP)
 * зазвичай не працює, тож vsync або вимикався, або давав 20-мс затримки на кадр.
 * Тут читаємо лічильник кадрів дисплейного конвеєра (PIPE_FRMCOUNT, G4X і новіші: 0x70040/0x71040/0x72040).
 * Без paging, тож MMIO доступний за фізичною адресою; BAR0 вище 4 ГБ не чіпаємо.
 * Нічого не пишемо у регістри GPU, окрім біту Memory Space у PCI Command.
 */
#include <stdint.h>
#include "../../../headers/PCI.h"
#include "../../../headers/i2c_dw.h"
#include "../../../headers/klog.h"

static volatile uint32_t *mmio;
static uint32_t pipe_off;          /* 0x70040 / 0x71040 / 0x72040 */
static int ok;
static uint16_t dev_id;
static int why;   /* 0 not run, 1 no Intel GPU, 2 BAR0 is I/O, 3 MMIO above 4 GB, 4 no base, 5 registers dead, 6 counter not moving, 7 ok */

static inline uint32_t rd(uint32_t off) { return mmio[off >> 2]; }

static int find_intel(pci_device_t *out) {
    static const uint8_t subs[2] = { 0x00, 0x80 };    /* VGA-сумісний, інший дисплейний */
    for (int s = 0; s < 2; s++)
        for (int i = 0; i < 4; i++) {
            pci_device_t d;
            if (!pci_find_class_n(0x03, subs[s], 0x00, i, &d)) break;
            if (d.vendor_id == 0x8086) { *out = d; return 1; }
        }
    return 0;
}

static void delay_ms(uint32_t ms) {
    uint64_t end = i2c_now() + (uint64_t)ms * i2c_cycles_per_ms();
    while (i2c_now() < end) __asm__ volatile ("pause");
}


/* ---- віртуальні відеоадаптери: що це за віртуалка і чи є в ній справжній vblank ---- */
static const char *vm_name;       /* NULL — не віртуалка / невідомо */
static int vm_no_vsync;           /* 1 — порт 0x3DA тут не відображає справжній retrace */

static void classify_vm(void) {
    for (int i = 0; i < 4; i++) {
        pci_device_t d;
        if (!pci_find_class_n(0x03, 0x00, 0x00, i, &d)) break;
        uint16_t v = d.vendor_id, id = d.device_id;
        if      (v == 0x1234 && id == 0x1111) { vm_name = "QEMU/Bochs VGA";       vm_no_vsync = 0; }
        else if (v == 0x1B36)                 { vm_name = "QEMU QXL/bochs-display"; vm_no_vsync = 0; }
        else if (v == 0x15AD)                 { vm_name = "VMware SVGA";          vm_no_vsync = 1; }
        else if (v == 0x80EE)                 { vm_name = "VirtualBox VGA";       vm_no_vsync = 1; }
        else if (v == 0x1AF4)                 { vm_name = "virtio-gpu";           vm_no_vsync = 1; }
        else if (v == 0x1013)                 { vm_name = "Cirrus (QEMU)";        vm_no_vsync = 1; }
        else continue;
        klog_ok("Відеоадаптер віртуалки: %s (%04x:%04x)%s", vm_name, v, id,
                vm_no_vsync ? ", vsync вимкнено (нема справжнього retrace)" : "");
        return;
    }
}

int gpu_vsync_blocked(void) { return vm_no_vsync; }
const char *gpu_vm_name(void) { return vm_name; }

int intel_gpu_init(void) {
    pci_device_t d;
    if (ok) return 1;
    classify_vm();
    if (!find_intel(&d)) { why = 1; return 0; }
    dev_id = d.device_id;

    if (d.bar0 & 1) { why = 2; return 0; }                          /* BAR0 — I/O, не MMIO */
    if (((d.bar0 >> 1) & 3) == 2 && d.bar1) {
        why = 3;          /* 64-бітний BAR вище 4 ГБ */
        klog_warn("Intel GPU %04x: MMIO вище 4 ГБ, пропускаю", d.device_id);
        return 0;
    }
    uint32_t base = d.bar0 & ~0xFu;
    if (!base) { why = 4; return 0; }

    uint16_t cmd = pci_config_read16(d.bus, d.slot, d.func, 0x04);
    if (!(cmd & 2)) pci_config_write16(d.bus, d.slot, d.func, 0x04, cmd | 2);

    mmio = (volatile uint32_t *)(uintptr_t)base;
    if (rd(0x70040) == 0xFFFFFFFFu && rd(0x71040) == 0xFFFFFFFFu) {
        why = 5;   /* регістри не відповідають */
        klog_warn("Intel GPU %04x: регістри недоступні", d.device_id);
        return 0;
    }

    /* який конвеєр реально працює: лічильник має змінитися за ~40 мс */
    static const uint32_t offs[3] = { 0x70040, 0x71040, 0x72040 };
    uint32_t a[3];
    for (int i = 0; i < 3; i++) a[i] = rd(offs[i]);
    delay_ms(40);
    for (int i = 0; i < 3; i++) {
        uint32_t b = rd(offs[i]);
        if (b != a[i] && b != 0xFFFFFFFFu && a[i] != 0xFFFFFFFFu) { pipe_off = offs[i]; break; }
    }
    if (!pipe_off) {
        why = 6;
        klog_warn("Intel GPU %04x: лічильник кадрів не рухається", d.device_id);
        return 0;
    }
    ok = 1; why = 7;
    klog_ok("Intel GPU %04x: vblank-лічильник (pipe %c)", d.device_id, 'A' + (int)((pipe_off - 0x70040) >> 12));
    return 1;
}

/* 1 — дочекалися нового кадру; 0 — не вийшло (викликач перейде на VGA / вимкне vsync) */
int intel_gpu_wait_vblank(void) {
    if (!ok) return 0;
    uint32_t c0 = rd(pipe_off);
    uint64_t dl = i2c_now() + 25ull * (uint64_t)i2c_cycles_per_ms();
    while (rd(pipe_off) == c0) {
        if (i2c_now() > dl) { ok = 0; return 0; }      /* зупинився — більше не пробуємо */
    }
    return 1;
}

int intel_gpu_present(void) { return ok; }
uint16_t intel_gpu_device_id(void) { return dev_id; }

static char rp[160];
static int rp_s(int n, const char *s) { while (*s && n < 159) rp[n++] = *s++; rp[n] = 0; return n; }
static int rp_h(int n, uint32_t v) { static const char H[] = "0123456789abcdef"; for (int i = 12; i >= 0; i -= 4) if (n < 159) rp[n++] = H[(v >> i) & 15]; rp[n] = 0; return n; }

const char *intel_gpu_report(void) {
    int n = 0;
    switch (why) {
    case 1:  rp_s(0, "GPU: no Intel display adapter (legacy VGA retrace sync only)"); break;
    case 7:  n = rp_s(0, "GPU: Intel 8086:"); n = rp_h(n, dev_id); n = rp_s(n, ", hardware vblank sync on pipe "); if (n < 158) { rp[n++] = (char)('A' + (int)((pipe_off - 0x70040) >> 12)); rp[n] = 0; } break;
    case 2:  n = rp_s(0, "GPU: Intel 8086:"); n = rp_h(n, dev_id); rp_s(n, ", BAR0 is I/O space, registers not reachable"); break;
    case 3:  n = rp_s(0, "GPU: Intel 8086:"); n = rp_h(n, dev_id); rp_s(n, ", registers are above 4 GB, not reachable (enable 4G decoding off)"); break;
    case 4:  n = rp_s(0, "GPU: Intel 8086:"); n = rp_h(n, dev_id); rp_s(n, ", BAR0 is empty"); break;
    case 5:  n = rp_s(0, "GPU: Intel 8086:"); n = rp_h(n, dev_id); rp_s(n, ", registers read as 0xFFFFFFFF"); break;
    case 6:  n = rp_s(0, "GPU: Intel 8086:"); n = rp_h(n, dev_id); rp_s(n, ", frame counter does not move (display on another pipe or off)"); break;
    default: rp_s(0, "GPU: Intel driver did not run"); break;
    }
    return rp;
}
