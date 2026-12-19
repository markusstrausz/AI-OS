#include "drivers/rtl8139.h"
#include "drivers/io.h"
#include "drivers/pci.h"
#include "drivers/serial.h"
#include "lib/kstring.h"
#include "lib/sync.h"
#include "mm/pmm.h"

#define RTL_RX_RING_BYTES 8192u

static int      g_ready = 0;
static uint16_t g_io = 0;
static uint8_t  g_mac[6];

static uint64_t g_rx_phys = 0;
static uint8_t *g_rx_virt = 0;
static uint32_t g_rx_off  = 0;

static uint64_t g_tx_phys = 0;
static uint8_t *g_tx_virt = 0;
static uint8_t  g_tx_cur  = 0;

static uint64_t g_tx_pkts = 0;
static uint64_t g_rx_pkts = 0;
static Spinlock g_rtl_lock = {0};

int rtl8139_init(void)
{
    g_ready = 0;
    const PciDevice *dev = pci_find_device(0x10EC, 0x8139);
    if (!dev)
        return -1;

    pci_enable_bus_master(dev);
    int is_io = 0;
    uint64_t bar0 = pci_get_bar(dev, 0, &is_io);
    if (!is_io || !bar0)
        return -1;
    g_io = (uint16_t)bar0;

    /* Power on & software reset */
    outb((uint16_t)(g_io + 0x52u), 0x00u);
    outb((uint16_t)(g_io + 0x37u), 0x10u);
    for (int i = 0; i < 100000 && (inb((uint16_t)(g_io + 0x37u)) & 0x10u); ++i)
        __asm__ volatile("pause");

    for (int i = 0; i < 6; ++i)
        g_mac[i] = inb((uint16_t)(g_io + (uint16_t)i));

    g_rx_phys = pmm_alloc_pages(4); /* 16 KiB (> 8192 + 16 + 1500) */
    g_tx_phys = pmm_alloc_pages(2); /* 8 KiB (4 x 2 KiB TX buffers) */
    if (!g_rx_phys || !g_tx_phys)
        return -1;

    g_rx_virt = (uint8_t *)(uintptr_t)phys_to_virt(g_rx_phys);
    g_tx_virt = (uint8_t *)(uintptr_t)phys_to_virt(g_tx_phys);
    g_rx_off  = 0;
    g_tx_cur  = 0;

    /* Set RX buffer, polling mode (IMR=0), accept broadcast/multicast/phys + WRAP */
    outl((uint16_t)(g_io + 0x30u), (uint32_t)g_rx_phys);
    outw((uint16_t)(g_io + 0x3Cu), 0x0000u);
    outw((uint16_t)(g_io + 0x3Eu), 0xFFFFu);
    outl((uint16_t)(g_io + 0x44u), 0x0000008Fu); /* AAP|APM|AM|AB|WRAP */
    outl((uint16_t)(g_io + 0x40u), 0x03000000u); /* TCR standard IFG + max DMA */
    outb((uint16_t)(g_io + 0x37u), 0x0Cu);       /* RE + TE */

    g_ready = 1;
    serial_printf("[RTL8139] NIC ready I/O=0x%x MAC=%02x:%02x:%02x:%02x:%02x:%02x\n",
                  (unsigned)g_io, g_mac[0], g_mac[1], g_mac[2], g_mac[3], g_mac[4], g_mac[5]);
    return 0;
}

int rtl8139_is_ready(void) { return g_ready; }

void rtl8139_get_mac(uint8_t mac_out[6])
{
    kmemcpy(mac_out, g_mac, 6);
}

int rtl8139_send(const void *data, uint16_t len)
{
    if (!g_ready || !data || len == 0 || len > 1792)
        return -1;

    uint64_t flags = spinlock_acquire(&g_rtl_lock);
    uint8_t slot = g_tx_cur;
    uint16_t tsd_port  = (uint16_t)(g_io + 0x10u + slot * 4u);
    uint16_t tsad_port = (uint16_t)(g_io + 0x20u + slot * 4u);

    for (int i = 0; i < 100000 && g_tx_pkts >= 4 && !(inl(tsd_port) & (1u << 15)); ++i)
        __asm__ volatile("pause");

    uint8_t *buf = g_tx_virt + (size_t)slot * 2048u;
    kmemcpy(buf, data, len);
    uint16_t send_len = (len < 60u) ? 60u : len;
    if (send_len > len)
        kmemset(buf + len, 0, send_len - len);

    outl(tsad_port, (uint32_t)(g_tx_phys + (uint64_t)slot * 2048u));
    outl(tsd_port, (uint32_t)(send_len & 0x1FFFu));

    g_tx_cur = (uint8_t)((slot + 1u) & 3u);
    ++g_tx_pkts;
    spinlock_release(&g_rtl_lock, flags);
    return 0;
}

int rtl8139_poll_rx(void *buf_out, uint16_t max_len)
{
    if (!g_ready || !buf_out)
        return 0;

    /* Bit 0 of CMD (0x37): BUFE = 1 means RX buffer is empty */
    if (inb((uint16_t)(g_io + 0x37u)) & 0x01u)
        return 0;

    const uint8_t *hdr = g_rx_virt + g_rx_off;
    uint16_t status  = (uint16_t)(hdr[0] | (hdr[1] << 8));
    uint16_t pkt_len = (uint16_t)(hdr[2] | (hdr[3] << 8));

    if ((status & 0x01u) == 0 || pkt_len < 8 || pkt_len > 2048) {
        /* Resync on corrupt status */
        outb((uint16_t)(g_io + 0x37u), 0x04u);
        g_rx_off = 0;
        outw((uint16_t)(g_io + 0x38u), (uint16_t)(0xFFF0u));
        outb((uint16_t)(g_io + 0x37u), 0x0Cu);
        return 0;
    }

    uint16_t frame_len = (uint16_t)(pkt_len - 4u); /* strip 4-byte FCS */
    uint16_t copy = (frame_len > max_len) ? max_len : frame_len;
    kmemcpy(buf_out, hdr + 4, copy);

    g_rx_off = (g_rx_off + pkt_len + 4u + 3u) & ~3u;
    if (g_rx_off >= RTL_RX_RING_BYTES)
        g_rx_off -= RTL_RX_RING_BYTES;

    outw((uint16_t)(g_io + 0x38u), (uint16_t)(g_rx_off - 16u));
    outw((uint16_t)(g_io + 0x3Eu), 0x0001u); /* Ack ROK in ISR */
    ++g_rx_pkts;
    return (int)copy;
}

uint64_t rtl8139_tx_packets(void) { return g_tx_pkts; }
uint64_t rtl8139_rx_packets(void) { return g_rx_pkts; }
