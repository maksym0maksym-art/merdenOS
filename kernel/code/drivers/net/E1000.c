#include <stdint.h>
#include <stddef.h>

#include "netdev.h"
#include "e1000.h"
#include "../../../headers/PCI.h"
#include "../../../headers/memory.h"
#include "../../../headers/klog.h"

#define REG_CTRL    0x0000
#define REG_STATUS  0x0008
#define REG_EERD    0x0014
#define REG_ICR     0x00C0
#define REG_IMC     0x00D8
#define REG_RCTL    0x0100
#define REG_TCTL    0x0400
#define REG_TIPG    0x0410
#define REG_RDBAL   0x2800
#define REG_RDBAH   0x2804
#define REG_RDLEN   0x2808
#define REG_RDH     0x2810
#define REG_RDT     0x2818
#define REG_TDBAL   0x3800
#define REG_TDBAH   0x3804
#define REG_TDLEN   0x3808
#define REG_TDH     0x3810
#define REG_TDT     0x3818
#define REG_MTA     0x5200
#define REG_RAL0    0x5400
#define REG_RAH0    0x5404

#define CTRL_ASDE   (1u << 5)
#define CTRL_SLU    (1u << 6)
#define CTRL_ILOS   (1u << 7)
#define CTRL_RST    (1u << 26)
#define CTRL_VME    (1u << 30)
#define CTRL_PHY_RST (1u << 31)

#define STATUS_LU   (1u << 1)

#define RCTL_EN     (1u << 1)
#define RCTL_BAM    (1u << 15)      
#define RCTL_SECRC  (1u << 26)       

#define TCTL_EN     (1u << 1)
#define TCTL_PSP    (1u << 3)
#define TCTL_CT     (0x0Fu << 4)
#define TCTL_COLD   (0x40u << 12)

#define TX_CMD_EOP  0x01
#define TX_CMD_IFCS 0x02
#define TX_CMD_RS   0x08
#define DESC_DD     0x01
#define RX_EOP      0x02

#define RX_N        32
#define TX_N        8
#define BUF_SIZE    2048

struct rx_desc {
    uint64_t addr;
    uint16_t length;
    uint16_t csum;
    uint8_t  status;
    uint8_t  errors;
    uint16_t special;
} __attribute__((packed));

struct tx_desc {
    uint64_t addr;
    uint16_t length;
    uint8_t  cso;
    uint8_t  cmd;
    uint8_t  status;
    uint8_t  css;
    uint16_t special;
} __attribute__((packed));

static volatile uint8_t *mmio;
static volatile struct rx_desc *rx_ring;
static volatile struct tx_desc *tx_ring;
static uint8_t *rx_buf[RX_N];
static uint8_t *tx_buf[TX_N];
static uint32_t rx_cur;
static uint32_t tx_cur;

static struct net_device g_dev;
static int g_ready;

static const uint16_t supported_ids[] = { 0x1004, 0x1008, 0x100E, 0x100F, 0x1010 };

static inline uint32_t rd(uint32_t r) { return *(volatile uint32_t *)(mmio + r); }
static inline void wr(uint32_t r, uint32_t v) { *(volatile uint32_t *)(mmio + r) = v; }

static void wait_ms(uint32_t ms)
{
    uint32_t t0 = klog_uptime_ms();
    while ((uint32_t)(klog_uptime_ms() - t0) < ms)
        __asm__ volatile ("pause");
}

static void zero(void *p, uint32_t n)
{
    volatile uint8_t *b = (volatile uint8_t *)p;
    for (uint32_t i = 0; i < n; i++) b[i] = 0;
}

static int id_supported(uint16_t id)
{
    for (uint32_t i = 0; i < sizeof(supported_ids) / sizeof(supported_ids[0]); i++)
        if (supported_ids[i] == id) return 1;
    return 0;
}

static int eeprom_read(uint8_t addr, uint16_t *out)
{
    wr(REG_EERD, 1u | ((uint32_t)addr << 8));
    for (uint32_t i = 0; i < 200000; i++) {
        uint32_t v = rd(REG_EERD);
        if (v & 0x10) { *out = (uint16_t)(v >> 16); return 0; }
    }
    return -1;
}

static int e1000_transmit(struct net_device *dev, const uint8_t *data, uint32_t len)
{
    (void)dev;
    if (!g_ready || len == 0 || len > BUF_SIZE) return NETDEV_ERR_INVALID;

    uint32_t idx = tx_cur;
    volatile struct tx_desc *d = &tx_ring[idx];

    /* чекаємо, поки карта звільнить дескриптор */
    uint32_t t0 = klog_uptime_ms();
    while (!(d->status & DESC_DD)) {
        if ((uint32_t)(klog_uptime_ms() - t0) > 20) return NETDEV_ERR;
    }

    for (uint32_t i = 0; i < len; i++) tx_buf[idx][i] = data[i];

    d->addr   = (uint64_t)(uint32_t)tx_buf[idx];
    d->length = (uint16_t)len;
    d->cso    = 0;
    d->css    = 0;
    d->special = 0;
    d->cmd    = TX_CMD_EOP | TX_CMD_IFCS | TX_CMD_RS;
    d->status = 0;

    tx_cur = (idx + 1) % TX_N;
    wr(REG_TDT, tx_cur);
    return NETDEV_OK;
}

static void e1000_poll(struct net_device *dev)
{
    static int in_poll;                   
    if (!g_ready || in_poll) return;
    in_poll = 1;

    for (int budget = 0; budget < RX_N; budget++) {
        volatile struct rx_desc *d = &rx_ring[rx_cur];
        if (!(d->status & DESC_DD)) break;

        uint32_t len = d->length;
        if ((d->status & RX_EOP) && d->errors == 0 && len > 0)
            netdev_receive(dev, rx_buf[rx_cur], len);

        d->status = 0;
        wr(REG_RDT, rx_cur);               
        rx_cur = (rx_cur + 1) % RX_N;
    }
    in_poll = 0;
}

int e1000_link_up(void)
{
    return g_ready && (rd(REG_STATUS) & STATUS_LU) ? 1 : 0;
}

struct net_device *e1000_dev(void)
{
    return g_ready ? &g_dev : 0;
}

int e1000_init(void)
{
    pci_device_t pd;
    int found = 0;

    for (int i = 0; i < 8; i++) {
        if (!pci_find_class_n(0x02, 0x00, 0x00, i, &pd)) break;
        if (pd.vendor_id == 0x8086 && id_supported(pd.device_id)) { found = 1; break; }
    }
    if (!found) return -1;

    if (pd.bar0 & 1u) return -2;                      
    if (((pd.bar0 >> 1) & 3u) == 2u && pd.bar1 != 0) return -3;   

    uint16_t cmd = pci_config_read16(pd.bus, pd.slot, pd.func, 0x04);
    cmd |= 0x0006;
    pci_config_write16(pd.bus, pd.slot, pd.func, 0x04, cmd);

    mmio = (volatile uint8_t *)(pd.bar0 & ~0xFu);

    wr(REG_IMC, 0xFFFFFFFFu);
    wr(REG_CTRL, rd(REG_CTRL) | CTRL_RST);
    wait_ms(20);
    wr(REG_IMC, 0xFFFFFFFFu);
    (void)rd(REG_ICR);

    uint32_t ctrl = rd(REG_CTRL);
    ctrl |= CTRL_ASDE | CTRL_SLU;
    ctrl &= ~(CTRL_ILOS | CTRL_VME | CTRL_PHY_RST);
    wr(REG_CTRL, ctrl);

    uint32_t ral = rd(REG_RAL0), rah = rd(REG_RAH0);
    if (ral == 0 && (rah & 0xFFFFu) == 0) {
        uint16_t w;
        for (int i = 0; i < 3; i++) {
            if (eeprom_read((uint8_t)i, &w) != 0) return -4;
            g_dev.mac[i * 2]     = (uint8_t)(w & 0xFF);
            g_dev.mac[i * 2 + 1] = (uint8_t)(w >> 8);
        }
    } else {
        g_dev.mac[0] = (uint8_t)(ral);        g_dev.mac[1] = (uint8_t)(ral >> 8);
        g_dev.mac[2] = (uint8_t)(ral >> 16);  g_dev.mac[3] = (uint8_t)(ral >> 24);
        g_dev.mac[4] = (uint8_t)(rah);        g_dev.mac[5] = (uint8_t)(rah >> 8);
    }

    ral = (uint32_t)g_dev.mac[0] | ((uint32_t)g_dev.mac[1] << 8) |
          ((uint32_t)g_dev.mac[2] << 16) | ((uint32_t)g_dev.mac[3] << 24);
    rah = (uint32_t)g_dev.mac[4] | ((uint32_t)g_dev.mac[5] << 8) | 0x80000000u; 
    wr(REG_RAL0, ral);
    wr(REG_RAH0, rah);
    for (uint32_t i = 0; i < 128; i++) wr(REG_MTA + i * 4, 0);

    /* RX */
    rx_ring = (volatile struct rx_desc *)kmalloc(sizeof(struct rx_desc) * RX_N);
    if (!rx_ring) return -5;
    zero((void *)rx_ring, sizeof(struct rx_desc) * RX_N);
    for (uint32_t i = 0; i < RX_N; i++) {
        rx_buf[i] = (uint8_t *)kmalloc(BUF_SIZE);
        if (!rx_buf[i]) return -5;
        rx_ring[i].addr = (uint64_t)(uint32_t)rx_buf[i];
        rx_ring[i].status = 0;
    }
    wr(REG_RDBAL, (uint32_t)rx_ring);
    wr(REG_RDBAH, 0);
    wr(REG_RDLEN, sizeof(struct rx_desc) * RX_N);
    wr(REG_RDH, 0);
    wr(REG_RDT, RX_N - 1);
    rx_cur = 0;
    wr(REG_RCTL, RCTL_EN | RCTL_BAM | RCTL_SECRC);

    tx_ring = (volatile struct tx_desc *)kmalloc(sizeof(struct tx_desc) * TX_N);
    if (!tx_ring) return -6;
    zero((void *)tx_ring, sizeof(struct tx_desc) * TX_N);
    for (uint32_t i = 0; i < TX_N; i++) {
        tx_buf[i] = (uint8_t *)kmalloc(BUF_SIZE);
        if (!tx_buf[i]) return -6;
        tx_ring[i].status = DESC_DD;        
    }
    wr(REG_TDBAL, (uint32_t)tx_ring);
    wr(REG_TDBAH, 0);
    wr(REG_TDLEN, sizeof(struct tx_desc) * TX_N);
    wr(REG_TDH, 0);
    wr(REG_TDT, 0);
    tx_cur = 0;
    wr(REG_TIPG, 0x0060200Au);
    wr(REG_TCTL, TCTL_EN | TCTL_PSP | TCTL_CT | TCTL_COLD);

    g_dev.name[0] = 'e'; g_dev.name[1] = 't'; g_dev.name[2] = 'h';
    g_dev.name[3] = '0'; g_dev.name[4] = 0;
    g_dev.mtu = 1500;
    g_dev.transmit = e1000_transmit;
    g_dev.poll = e1000_poll;
    g_dev.driver_data = 0;

    g_ready = 1;
    int rc = netdev_register(&g_dev);
    if (rc != NETDEV_OK) { g_ready = 0; return -7; }

    wait_ms(50);                             
    return 0;
}