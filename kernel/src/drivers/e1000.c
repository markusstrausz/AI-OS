#include "drivers/e1000.h"
#include "drivers/pci.h"
#include "drivers/serial.h"
#include "lib/kstring.h"
#include "lib/sync.h"
#include "mm/pmm.h"
#include "mm/vmm.h"

#define E1000_NUM_RX 32
#define E1000_NUM_TX 32
#define E1000_BUF_SZ 2048

/* Registers */
#define E1000_REG_CTRL   0x0000
#define E1000_REG_STATUS 0x0008
#define E1000_REG_EERD   0x0014
#define E1000_REG_IMS    0x00D0
#define E1000_REG_IMC    0x00D8
#define E1000_REG_RCTL   0x0100
#define E1000_REG_TCTL   0x0400
#define E1000_REG_TIPG   0x0410
#define E1000_REG_RDBAL  0x2800
#define E1000_REG_RDBAH  0x2804
#define E1000_REG_RDLEN  0x2808
#define E1000_REG_RDH    0x2810
#define E1000_REG_RDT    0x2818
#define E1000_REG_TDBAL  0x3800
#define E1000_REG_TDBAH  0x3804
#define E1000_REG_TDLEN  0x3808
#define E1000_REG_TDH    0x3810
#define E1000_REG_TDT    0x3818
#define E1000_REG_MTA    0x5200
#define E1000_REG_RAL    0x5400
#define E1000_REG_RAH    0x5404

typedef struct __attribute__((packed)) {
    uint64_t addr;
    uint16_t length;
    uint16_t csum;
    uint8_t  status;
    uint8_t  errors;
    uint16_t special;
} E1000RxDesc;

typedef struct __attribute__((packed)) {
    uint64_t addr;
    uint16_t length;
    uint8_t  cso;
    uint8_t  cmd;
    uint8_t  status;
    uint8_t  css;
    uint16_t special;
} E1000TxDesc;

static volatile uint8_t *g_mmio = 0;
static int g_ready = 0;
static uint8_t g_mac[6];

static E1000RxDesc *g_rx_descs = 0;
static E1000TxDesc *g_tx_descs = 0;
static uint8_t *g_rx_bufs = 0;
static uint8_t *g_tx_bufs = 0;
static uint64_t g_rx_bufs_phys = 0;
static uint64_t g_tx_bufs_phys = 0;
static uint32_t g_rx_cur = 0;
static uint32_t g_tx_cur = 0;
static uint64_t g_tx_pkts = 0;
static uint64_t g_rx_pkts = 0;
static Spinlock g_tx_lock = {0};

static inline uint32_t e_read(uint32_t reg)
{
    return *(volatile uint32_t *)(g_mmio + reg);
}

static inline void e_write(uint32_t reg, uint32_t val)
{
    *(volatile uint32_t *)(g_mmio + reg) = val;
}

static uint16_t eeprom_read(uint8_t addr)
{
    e_write(E1000_REG_EERD, ((uint32_t)addr << 8) | 1u);
    for (int i = 0; i < 10000; ++i) {
        uint32_t v = e_read(E1000_REG_EERD);
        if (v & (1u << 4))
            return (uint16_t)(v >> 16);
        __asm__ volatile("pause");
    }
    return 0;
}

static void read_mac(void)
{
    uint32_t ral = e_read(E1000_REG_RAL);
    uint32_t rah = e_read(E1000_REG_RAH);
    if (ral != 0 && (rah & 0xFFFFu) != 0) {
        g_mac[0] = (uint8_t)(ral & 0xFFu);
        g_mac[1] = (uint8_t)((ral >> 8) & 0xFFu);
        g_mac[2] = (uint8_t)((ral >> 16) & 0xFFu);
        g_mac[3] = (uint8_t)((ral >> 24) & 0xFFu);
        g_mac[4] = (uint8_t)(rah & 0xFFu);
        g_mac[5] = (uint8_t)((rah >> 8) & 0xFFu);
        return;
    }

    uint16_t w0 = eeprom_read(0);
    uint16_t w1 = eeprom_read(1);
    uint16_t w2 = eeprom_read(2);
    g_mac[0] = (uint8_t)(w0 & 0xFFu);
    g_mac[1] = (uint8_t)(w0 >> 8);
    g_mac[2] = (uint8_t)(w1 & 0xFFu);
    g_mac[3] = (uint8_t)(w1 >> 8);
    g_mac[4] = (uint8_t)(w2 & 0xFFu);
    g_mac[5] = (uint8_t)(w2 >> 8);
}

int e1000_init(void)
{
    g_ready = 0;
    const PciDevice *dev = pci_find_device(0x8086, 0x100E);
    if (!dev) dev = pci_find_device(0x8086, 0x10D3);
    if (!dev) dev = pci_find_device(0x8086, 0x100F);
    if (!dev) {
        const PciDevice *net = pci_find_class(0x02, 0x00, -1);
        if (net && net->vendor_id == 0x8086)
            dev = net;
    }
    if (!dev) {
        serial_puts("[e1000] No Intel e1000 NIC found\n");
        return -1;
    }

    pci_enable_bus_master(dev);
    uint64_t bar0 = pci_get_bar(dev, 0, 0);
    if (!bar0)
        return -1;

    uint64_t mmio_virt = vmm_map_mmio(bar0, 0x20000);
    if (!mmio_virt)
        return -1;
    g_mmio = (volatile uint8_t *)(uintptr_t)mmio_virt;

    /* Reset NIC & disable interrupts (clean polling) */
    e_write(E1000_REG_IMC, 0xFFFFFFFFu);
    e_write(E1000_REG_CTRL, e_read(E1000_REG_CTRL) | (1u << 26)); /* RST */
    for (int i = 0; i < 100000 && (e_read(E1000_REG_CTRL) & (1u << 26)); ++i)
        __asm__ volatile("pause");
    e_write(E1000_REG_IMC, 0xFFFFFFFFu);

    /* Link up (SLU | ASDE) */
    e_write(E1000_REG_CTRL, (e_read(E1000_REG_CTRL) | (1u << 6) | (1u << 5)) & ~(1u << 31));

    read_mac();
    for (int i = 0; i < 128; ++i)
        e_write(E1000_REG_MTA + (uint32_t)(i * 4), 0);

    uint64_t desc_phys = pmm_alloc_page();
    g_rx_bufs_phys     = pmm_alloc_pages(16); /* 64 KiB = 32 * 2 KiB */
    g_tx_bufs_phys     = pmm_alloc_pages(16);
    if (!desc_phys || !g_rx_bufs_phys || !g_tx_bufs_phys)
        return -1;

    uint8_t *desc_virt = (uint8_t *)(uintptr_t)phys_to_virt(desc_phys);
    g_rx_descs = (E1000RxDesc *)desc_virt;
    g_tx_descs = (E1000TxDesc *)(desc_virt + 2048);
    g_rx_bufs  = (uint8_t *)(uintptr_t)phys_to_virt(g_rx_bufs_phys);
    g_tx_bufs  = (uint8_t *)(uintptr_t)phys_to_virt(g_tx_bufs_phys);

    for (int i = 0; i < E1000_NUM_RX; ++i) {
        g_rx_descs[i].addr   = g_rx_bufs_phys + (uint64_t)i * E1000_BUF_SZ;
        g_rx_descs[i].status = 0;
    }
    for (int i = 0; i < E1000_NUM_TX; ++i) {
        g_tx_descs[i].addr   = g_tx_bufs_phys + (uint64_t)i * E1000_BUF_SZ;
        g_tx_descs[i].status = 1u; /* Descriptor Done */
        g_tx_descs[i].cmd    = 0;
    }

    /* Setup RX ring */
    e_write(E1000_REG_RDBAL, (uint32_t)(desc_phys & 0xFFFFFFFFu));
    e_write(E1000_REG_RDBAH, (uint32_t)(desc_phys >> 32));
    e_write(E1000_REG_RDLEN, E1000_NUM_RX * sizeof(E1000RxDesc));
    e_write(E1000_REG_RDH, 0);
    e_write(E1000_REG_RDT, E1000_NUM_RX - 1);
    e_write(E1000_REG_RCTL, (1u << 1) | (1u << 3) | (1u << 4) | (1u << 15) | (1u << 26));
    /* EN | UPE | MPE | BAM | SECRC */

    /* Setup TX ring */
    uint64_t tx_phys = desc_phys + 2048;
    e_write(E1000_REG_TDBAL, (uint32_t)(tx_phys & 0xFFFFFFFFu));
    e_write(E1000_REG_TDBAH, (uint32_t)(tx_phys >> 32));
    e_write(E1000_REG_TDLEN, E1000_NUM_TX * sizeof(E1000TxDesc));
    e_write(E1000_REG_TDH, 0);
    e_write(E1000_REG_TDT, 0);
    e_write(E1000_REG_TCTL, (1u << 1) | (1u << 3) | (15u << 4) | (64u << 12));
    e_write(E1000_REG_TIPG, 0x0060200Au);

    g_rx_cur = 0;
    g_tx_cur = 0;
    g_ready  = 1;

    serial_printf("[e1000] NIC ready MAC=%02x:%02x:%02x:%02x:%02x:%02x\n",
                  g_mac[0], g_mac[1], g_mac[2], g_mac[3], g_mac[4], g_mac[5]);
    return 0;
}

int e1000_is_ready(void) { return g_ready; }

void e1000_get_mac(uint8_t mac_out[6])
{
    kmemcpy(mac_out, g_mac, 6);
}

int e1000_send(const void *data, uint16_t len)
{
    if (!g_ready || !data || len == 0 || len > E1000_BUF_SZ)
        return -1;

    uint64_t flags = spinlock_acquire(&g_tx_lock);
    uint32_t idx = g_tx_cur;
    E1000TxDesc *d = &g_tx_descs[idx];
    for (int i = 0; i < 100000 && !(d->status & 1u); ++i)
        __asm__ volatile("pause");

    kmemcpy(g_tx_bufs + (size_t)idx * E1000_BUF_SZ, data, len);
    d->length = len;
    d->cmd    = (1u << 0) | (1u << 1) | (1u << 3); /* EOP | IFCS | RS */
    d->status = 0;

    g_tx_cur = (idx + 1) % E1000_NUM_TX;
    __asm__ volatile("" ::: "memory");
    e_write(E1000_REG_TDT, g_tx_cur);
    ++g_tx_pkts;
    spinlock_release(&g_tx_lock, flags);
    return 0;
}

int e1000_poll_rx(void *buf_out, uint16_t max_len)
{
    if (!g_ready || !buf_out)
        return 0;

    E1000RxDesc *d = &g_rx_descs[g_rx_cur];
    if ((d->status & 1u) == 0)
        return 0;

    uint16_t len = d->length;
    uint16_t copy = (len > max_len) ? max_len : len;
    kmemcpy(buf_out, g_rx_bufs + (size_t)g_rx_cur * E1000_BUF_SZ, copy);

    d->status = 0;
    uint32_t old = g_rx_cur;
    g_rx_cur = (g_rx_cur + 1) % E1000_NUM_RX;
    e_write(E1000_REG_RDT, old);
    ++g_rx_pkts;
    return (int)copy;
}

uint64_t e1000_tx_packets(void) { return g_tx_pkts; }
uint64_t e1000_rx_packets(void) { return g_rx_pkts; }
