/* Intel Wi-Fi (iwlwifi family) bring-up, phase 1: find the card, read its identity, optionally wake the MAC and read the MAC address.
 *
 * Default (no GRUB option): READ-ONLY. Only PCI config space and a few CSR registers are read, nothing is written to the card
 * except enabling memory decoding / bus mastering in the PCI command register.
 * With  wifi=probe  in the GRUB cmdline: the standard "NIC ready" handshake and a MAC-access request are performed, and the
 * factory MAC address is read from the periphery registers.
 *
 * Register offsets are the ones used by Linux iwlwifi (iwl-csr.h / iwl-prph.h). The firmware, the 802.11 state machine and WPA2
 * come in later phases - see the plan in INTEGRATE.txt. */
#include <stdint.h>
#include "wifi.h"
#include "../../../headers/PCI.h"
#include "../../../headers/klog.h"
#include "../../../headers/i2c_dw.h"

#define CSR_HW_IF_CONFIG   0x000
#define CSR_GP_CNTRL       0x024
#define CSR_HW_REV         0x028
#define CSR_HW_RF_ID       0x09C
#define HBUS_PRPH_RADDR    0x448
#define HBUS_PRPH_RDAT     0x450
#define WFMP_MAC_ADDR_0    0xA03080u
#define WFMP_MAC_ADDR_1    0xA03084u

#define IF_NIC_READY       0x00400000u
#define IF_PREPARE         0x08000000u
#define GP_CLOCK_READY     0x00000001u
#define GP_INIT_DONE       0x00000004u
#define GP_MAC_ACCESS_REQ  0x00000008u
#define GP_GOING_TO_SLEEP  0x00000010u

static volatile uint32_t *mm;
static char line0[128], line1[128];

static uint32_t rd(uint32_t off) { return mm[off >> 2]; }
static void wr(uint32_t off, uint32_t v) { mm[off >> 2] = v; }

static void wait_ms(uint32_t ms) {
    uint64_t end = i2c_now() + (uint64_t)ms * (uint64_t)i2c_cycles_per_ms();
    while (i2c_now() < end) __asm__ volatile ("pause");
}
/* poll (reg & mask) == val for up to ms milliseconds */
static int poll(uint32_t off, uint32_t mask, uint32_t val, uint32_t ms) {
    uint64_t end = i2c_now() + (uint64_t)ms * (uint64_t)i2c_cycles_per_ms();
    do { if ((rd(off) & mask) == val) return 1; } while (i2c_now() < end);
    return (rd(off) & mask) == val;
}

static int sc(char *b, int n, const char *s) { while (*s && n < 127) b[n++] = *s++; b[n] = 0; return n; }
static int sx(char *b, int n, uint32_t v, int digits) {
    static const char H[] = "0123456789abcdef";
    for (int i = (digits - 1) * 4; i >= 0; i -= 4) if (n < 127) b[n++] = H[(v >> i) & 15];
    b[n] = 0; return n;
}

static const char *family(uint16_t d) {
    switch (d) {
    case 0x9DF0: case 0xA370: case 0x31DC: case 0x30DC: case 0x34F0: case 0x02F0: case 0x06F0: case 0x2526: case 0x271B: case 0x271C:
        return "9000 series (9260/9462/9560)";
    case 0x2723: case 0x2720: case 0x43F0: case 0xA0F0: case 0x51F0: case 0x54F0: case 0x7A70: case 0x7AF0:
        return "AX200/AX201/AX211 class";
    default: return "unknown Intel Wi-Fi";
    }
}

/* PRPH (periphery) register through the indirect window; the caller holds MAC access */
static uint32_t prph_read(uint32_t reg) {
    wr(HBUS_PRPH_RADDR, (reg & 0x000FFFFFu) | (3u << 24));
    return rd(HBUS_PRPH_RDAT);
}

int iwl_probe(int deep) {
    line0[0] = line1[0] = 0;
    pci_device_t d; int found = 0;
    for (int i = 0; i < 8; i++) {
        if (!pci_find_class_n(0x02, 0x80, 0x00, i, &d)) break;
        if (d.vendor_id == 0x8086) { found = 1; break; }
    }
    if (!found) return 0;

    int n = sc(line0, 0, "Intel Wi-Fi 8086:"); n = sx(line0, n, d.device_id, 4); n = sc(line0, n, ", "); sc(line0, n, family(d.device_id));

    uint32_t bar = pci_config_read32(d.bus, d.slot, d.func, 0x10);
    if ((bar & 1) || ((bar & 6) == 4 && pci_config_read32(d.bus, d.slot, d.func, 0x14) != 0)) { sc(line1, 0, "registers are I/O or above 4 GB: not reachable"); return 1; }
    uint32_t base = bar & ~0xFu;
    if (!base) { sc(line1, 0, "BAR0 is empty"); return 1; }

    uint16_t cmd = pci_config_read16(d.bus, d.slot, d.func, 0x04);
    pci_config_write16(d.bus, d.slot, d.func, 0x04, cmd | 0x6);          /* memory space + bus master */

    /* power state D0 (PCI power management capability) */
    if (pci_config_read16(d.bus, d.slot, d.func, 0x06) & 0x10) {
        uint32_t p = pci_config_read32(d.bus, d.slot, d.func, 0x34) & 0xFC;
        for (int g = 0; p && g < 16; g++) {
            uint32_t h = pci_config_read32(d.bus, d.slot, d.func, p);
            if ((h & 0xFF) == 0x01) {
                uint32_t pm = pci_config_read32(d.bus, d.slot, d.func, p + 4);
                if (pm & 3) { pci_config_write32(d.bus, d.slot, d.func, p + 4, pm & ~3u); wait_ms(12); }
                break;
            }
            p = (h >> 8) & 0xFC;
        }
    }

    mm = (volatile uint32_t *)(uintptr_t)base;
    uint32_t hw_rev = rd(CSR_HW_REV), rf_id = rd(CSR_HW_RF_ID), gp = rd(CSR_GP_CNTRL), ifc = rd(CSR_HW_IF_CONFIG);
    if (hw_rev == 0xFFFFFFFFu && gp == 0xFFFFFFFFu) { sc(line1, 0, "card does not answer (registers read as ffffffff)"); return 1; }
    n = sc(line1, 0, "hw_rev "); n = sx(line1, n, hw_rev, 8); n = sc(line1, n, " rf_id "); n = sx(line1, n, rf_id, 8);
    n = sc(line1, n, " gp "); n = sx(line1, n, gp, 8);
    klog_ok("iwl: %s", line0);
    klog_ok("iwl: %s  if_config %08x", line1, ifc);

    if (!deep) return 1;                                                   /* read-only mode ends here */

    /* "NIC ready" handshake, then request MAC access */
    wr(CSR_HW_IF_CONFIG, rd(CSR_HW_IF_CONFIG) | IF_NIC_READY);
    int ready = poll(CSR_HW_IF_CONFIG, IF_NIC_READY, IF_NIC_READY, 50);
    if (!ready) {
        wr(CSR_HW_IF_CONFIG, rd(CSR_HW_IF_CONFIG) | IF_PREPARE);
        ready = poll(CSR_HW_IF_CONFIG, IF_NIC_READY, IF_NIC_READY, 150);
        wr(CSR_HW_IF_CONFIG, rd(CSR_HW_IF_CONFIG) | IF_NIC_READY);
    }
    if (!ready) { n = sc(line1, n, " | NIC never became ready"); klog_warn("iwl: NIC never became ready"); return 1; }
    wr(CSR_GP_CNTRL, rd(CSR_GP_CNTRL) | GP_INIT_DONE);
    poll(CSR_GP_CNTRL, GP_CLOCK_READY, GP_CLOCK_READY, 25);
    wr(CSR_GP_CNTRL, rd(CSR_GP_CNTRL) | GP_MAC_ACCESS_REQ);
    if (!poll(CSR_GP_CNTRL, GP_CLOCK_READY | GP_GOING_TO_SLEEP, GP_CLOCK_READY, 150)) {
        n = sc(line1, n, " | MAC clock not ready"); klog_warn("iwl: MAC clock not ready");
        wr(CSR_GP_CNTRL, rd(CSR_GP_CNTRL) & ~GP_MAC_ACCESS_REQ);
        return 1;
    }
    uint32_t m0 = prph_read(WFMP_MAC_ADDR_0), m1 = prph_read(WFMP_MAC_ADDR_1);
    wr(CSR_GP_CNTRL, rd(CSR_GP_CNTRL) & ~GP_MAC_ACCESS_REQ);
    n = sc(line1, n, " | MAC regs "); n = sx(line1, n, m0, 8); n = sc(line1, n, " "); n = sx(line1, n, m1, 8);
    klog_ok("iwl: MAC registers %08x %08x (expected address: bytes of the first word reversed + 2 bytes of the second)", m0, m1);
    return 1;
}

const char *iwl_line(int i) { return i == 0 ? line0 : line1; }
