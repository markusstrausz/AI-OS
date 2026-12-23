#include "drivers/virtio_net.h"
#include "drivers/io.h"
#include "drivers/pci.h"
#include "drivers/serial.h"
#include "lib/kstring.h"
#include "lib/sync.h"
#include "mm/pmm.h"

#define VIRTIO_STATUS_ACK        1u
#define VIRTIO_STATUS_DRIVER     2u
#define VIRTIO_STATUS_DRIVER_OK  4u
#define VIRTIO_STATUS_FEATURES_OK 8u
#define VIRTIO_STATUS_FAILED     128u

#define VIRTIO_F_MAC             (1u << 5)
#define VIRTIO_F_ANY_LAYOUT      (1u << 27)
#define VIRTIO_DESC_F_WRITE      2u
#define VIRTIO_QUEUE_SIZE        32u
#define VIRTIO_BUF_SIZE          2048u
#define VIRTIO_NET_HDR_SIZE      10u
#define VIRTIO_RX_CHAINS         16u

typedef struct __attribute__((packed)) {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
} VirtioDesc;

typedef struct __attribute__((packed)) {
    uint8_t  flags;
    uint8_t  gso_type;
    uint16_t hdr_len;
    uint16_t gso_size;
    uint16_t csum_start;
    uint16_t csum_offset;
} VirtioNetHdr;

typedef struct __attribute__((packed)) {
    uint16_t flags;
    uint16_t idx;
    uint16_t ring[32];
} VirtioAvail;

typedef struct __attribute__((packed)) {
    uint32_t id;
    uint32_t len;
} VirtioUsedElem;

typedef struct __attribute__((packed)) {
    uint16_t flags;
    uint16_t idx;
    VirtioUsedElem ring[32];
} VirtioUsed;

static int g_ready;
static uint16_t g_io;
static uint8_t g_mac[6];
static uint64_t g_rx_phys, g_tx_phys;
static uint64_t g_rx_buf_phys, g_tx_buf_phys, g_rx_hdr_phys, g_tx_hdr_phys;
static uint8_t *g_rx_buf, *g_tx_buf, *g_rx_hdr, *g_tx_hdr;
static VirtioDesc *g_rx_desc, *g_tx_desc;
static VirtioAvail *g_rx_avail, *g_tx_avail;
static VirtioUsed *g_rx_used, *g_tx_used;
static uint16_t g_rx_avail_idx, g_tx_avail_idx;
static uint16_t g_rx_used_idx, g_tx_used_idx;
static uint64_t g_tx_packets, g_rx_packets;
static Spinlock g_tx_lock;
static int g_tx_debug_once, g_rx_debug_once;

static inline uint32_t vr32(uint16_t off) { return inl((uint16_t)(g_io + off)); }
static inline void vw32(uint16_t off, uint32_t v) { outl((uint16_t)(g_io + off), v); }
static inline uint16_t vr16(uint16_t off) { return inw((uint16_t)(g_io + off)); }
static inline void vw16(uint16_t off, uint16_t v) { outw((uint16_t)(g_io + off), v); }
static inline uint8_t vr8(uint16_t off) { return inb((uint16_t)(g_io + off)); }
static inline void vw8(uint16_t off, uint8_t v) { outb((uint16_t)(g_io + off), v); }

static void vrq_reset(void)
{
    vw8(18, 0);
    (void)vr8(18);
}

static int vrq_setup(uint16_t q, uint64_t desc_phys, uint64_t avail_phys,
                     uint64_t used_phys)
{
    vw16(14, q);
    uint16_t size = vr16(12);
    if (size < VIRTIO_QUEUE_SIZE)
        return -1;
    vw16(12, VIRTIO_QUEUE_SIZE);
    vw32(8, (uint32_t)(desc_phys >> 12));
    uint64_t desc_readback = (uint64_t)vr32(8) << 12;
    if (desc_readback != desc_phys)
        return -1;
    vw32(8, (uint32_t)(desc_phys >> 12));
    (void)avail_phys;
    (void)used_phys;
    return 0;
}

int virtio_net_init(void)
{
    g_ready = 0;
    serial_puts("[VIRTIO] Net disabled: RX/TX Used-Ring completion not verified\n");
    return -1;

    const PciDevice *dev = pci_find_device(0x1AF4, 0x1000);
    if (!dev)
        dev = pci_find_device(0x1AF4, 0x1041);
    if (!dev)
        return -1;

    pci_enable_bus_master(dev);
    int is_io = 0;
    uint64_t bar0 = pci_get_bar(dev, 0, &is_io);
    if (!bar0 || !is_io)
        return -1;
    g_io = (uint16_t)bar0;

    vrq_reset();
    vw8(18, VIRTIO_STATUS_ACK);
    vw8(18, VIRTIO_STATUS_ACK | VIRTIO_STATUS_DRIVER);

    uint32_t features = vr32(0);
    if (dev->device_id == 0x1000) {
        vw32(4, features & VIRTIO_F_MAC);
    } else {
        /* Modern MMIO structures are not implemented with the legacy I/O register set. */
        vw8(18, VIRTIO_STATUS_FAILED);
        return -1;
    }

    g_rx_phys = pmm_alloc_pages(2);
    g_tx_phys = pmm_alloc_pages(2);
    g_rx_buf_phys = pmm_alloc_pages(8);
    g_tx_buf_phys = pmm_alloc_pages(8);
    g_rx_hdr_phys = pmm_alloc_page();
    g_tx_hdr_phys = pmm_alloc_page();
    if (!g_rx_phys || !g_tx_phys || !g_rx_buf_phys || !g_tx_buf_phys ||
        !g_rx_hdr_phys || !g_tx_hdr_phys)
        return -1;

    g_rx_desc = (VirtioDesc *)(uintptr_t)phys_to_virt(g_rx_phys);
    g_rx_avail = (VirtioAvail *)(uintptr_t)phys_to_virt(g_rx_phys + sizeof(VirtioDesc) * VIRTIO_QUEUE_SIZE);
    g_rx_used = (VirtioUsed *)(uintptr_t)phys_to_virt(g_rx_phys + PAGE_SIZE);

    g_tx_desc = (VirtioDesc *)(uintptr_t)phys_to_virt(g_tx_phys);
    g_tx_avail = (VirtioAvail *)(uintptr_t)phys_to_virt(g_tx_phys + sizeof(VirtioDesc) * VIRTIO_QUEUE_SIZE);
    g_tx_used = (VirtioUsed *)(uintptr_t)phys_to_virt(g_tx_phys + PAGE_SIZE);
    g_rx_buf = (uint8_t *)(uintptr_t)phys_to_virt(g_rx_buf_phys);
    g_tx_buf = (uint8_t *)(uintptr_t)phys_to_virt(g_tx_buf_phys);
    g_rx_hdr = (uint8_t *)(uintptr_t)phys_to_virt(g_rx_hdr_phys);
    g_tx_hdr = (uint8_t *)(uintptr_t)phys_to_virt(g_tx_hdr_phys);

    /* RX and TX buffers are in separate BDL-like allocations. */
    kmemset(g_rx_desc, 0, PAGE_SIZE);
    kmemset(g_rx_avail, 0, PAGE_SIZE);
    kmemset(g_rx_used, 0, PAGE_SIZE);
    kmemset(g_tx_desc, 0, PAGE_SIZE);
    kmemset(g_tx_avail, 0, PAGE_SIZE);
    kmemset(g_tx_used, 0, PAGE_SIZE);

    kmemset(g_rx_hdr, 0, PAGE_SIZE);
    kmemset(g_tx_hdr, 0, PAGE_SIZE);
    for (uint16_t i = 0; i < VIRTIO_RX_CHAINS; ++i) {
        uint16_t hdr_desc = (uint16_t)(i * 2u);
        uint16_t pkt_desc = (uint16_t)(hdr_desc + 1u);
        g_rx_desc[hdr_desc].addr = g_rx_hdr_phys + (uint64_t)i * VIRTIO_NET_HDR_SIZE;
        g_rx_desc[hdr_desc].len = VIRTIO_NET_HDR_SIZE;
        g_rx_desc[hdr_desc].flags = VIRTIO_DESC_F_WRITE | 1u;
        g_rx_desc[hdr_desc].next = pkt_desc;
        g_rx_desc[pkt_desc].addr = g_rx_buf_phys + (uint64_t)i * VIRTIO_BUF_SIZE;
        g_rx_desc[pkt_desc].len = VIRTIO_BUF_SIZE;
        g_rx_desc[pkt_desc].flags = VIRTIO_DESC_F_WRITE;
        g_rx_desc[pkt_desc].next = 0;
        g_rx_avail->ring[i] = hdr_desc;
    }
    g_rx_avail_idx = VIRTIO_RX_CHAINS;
    g_rx_avail->idx = g_rx_avail_idx;
    g_tx_avail_idx = 0;
    g_tx_avail->idx = 0;
    g_rx_used_idx = 0;
    g_tx_used_idx = 0;

    if (vrq_setup(0, g_rx_phys, g_rx_phys + PAGE_SIZE,
                  g_rx_phys + 2 * PAGE_SIZE) != 0)
        return -1;
    if (vrq_setup(1, g_tx_phys, g_tx_phys + PAGE_SIZE,
                  g_tx_phys + 2 * PAGE_SIZE) != 0)
        return -1;

    uint16_t mac_off = 20;
    for (int i = 0; i < 6; ++i)
        g_mac[i] = inb((uint16_t)(g_io + mac_off + i));

    vw8(18, VIRTIO_STATUS_ACK | VIRTIO_STATUS_DRIVER |
            VIRTIO_STATUS_DRIVER_OK);
    vw16(16, 0); /* Notify RX queue only after DRIVER_OK. */

    g_ready = 1;
    vw16(14, 0);
    serial_printf("[VIRTIO] Net ready MAC=%02x:%02x:%02x:%02x:%02x:%02x rx_desc=0x%llx rx_avail=0x%llx rx_used=0x%llx\n",
                  g_mac[0], g_mac[1], g_mac[2], g_mac[3], g_mac[4], g_mac[5],
                  (unsigned long long)g_rx_phys,
                  (unsigned long long)(g_rx_phys + sizeof(VirtioDesc) * VIRTIO_QUEUE_SIZE),
                  (unsigned long long)(g_rx_phys + PAGE_SIZE));
    serial_printf("[VIRTIO] RX queue PFN=%u avail_idx=%u used_idx=%u\n",
                  (unsigned)vr32(8),
                  (unsigned)g_rx_avail_idx,
                  (unsigned)g_rx_used->idx);
    return 0;
}

int virtio_net_is_ready(void)
{
    return g_ready;
}

void virtio_net_get_mac(uint8_t mac_out[6])
{
    if (mac_out)
        kmemcpy(mac_out, g_mac, 6);
}

int virtio_net_send(const void *data, uint16_t len)
{
    if (!g_ready || !data || len == 0 || len + VIRTIO_NET_HDR_SIZE > VIRTIO_BUF_SIZE)
        return -1;

    uint64_t flags = spinlock_acquire(&g_tx_lock);
    if (g_tx_used->idx != g_tx_used_idx) {
        g_tx_used_idx = g_tx_used->idx;
    }

    if (g_tx_avail_idx - g_tx_used_idx > VIRTIO_QUEUE_SIZE) {
        spinlock_release(&g_tx_lock, flags);
        return -2;
    }

    VirtioNetHdr *hdr = (VirtioNetHdr *)(uintptr_t)g_tx_hdr;
    kmemset(hdr, 0, sizeof(*hdr));
    kmemcpy(g_tx_buf, data, len);
    uint16_t frame_len = len;
    if (frame_len < 60u) {
        kmemset(g_tx_buf + len, 0, (size_t)60u - len);
        frame_len = 60u;
    }

    g_tx_desc[0].addr = g_tx_hdr_phys;
    g_tx_desc[0].len = VIRTIO_NET_HDR_SIZE;
    g_tx_desc[0].flags = 1u;
    g_tx_desc[0].next = 1;
    g_tx_desc[1].addr = g_tx_buf_phys;
    g_tx_desc[1].len = frame_len;
    g_tx_desc[1].flags = 0;
    g_tx_desc[1].next = 0;

    g_tx_avail->ring[g_tx_avail_idx % VIRTIO_QUEUE_SIZE] = 0;
    ++g_tx_avail_idx;
    g_tx_avail->idx = g_tx_avail_idx;
    vw16(16, 1);

    if (!g_tx_debug_once) {
        g_tx_debug_once = 1;
        serial_printf("[VIRTIO] TX notify queue=1 len=%u avail_idx=%u\n",
                      (unsigned)frame_len, (unsigned)g_tx_avail_idx);
        serial_printf("[VIRTIO] TX raw used_idx=%u elem.id=%u elem.len=%u\n",
                      (unsigned)g_tx_used->idx,
                      (unsigned)g_tx_used->ring[0].id,
                      (unsigned)g_tx_used->ring[0].len);
    }

    ++g_tx_packets;
    spinlock_release(&g_tx_lock, flags);
    return 0;
}

int virtio_net_poll_rx(void *buf_out, uint16_t max_len)
{
    if (!g_ready || !buf_out)
        return 0;

    static int tx_used_logged;
    if (!tx_used_logged && g_tx_used->idx != g_tx_used_idx) {
        tx_used_logged = 1;
        serial_printf("[VIRTIO] TX completion used_idx=%u id=%u len=%u\n",
                      (unsigned)g_tx_used->idx,
                      (unsigned)g_tx_used->ring[g_tx_used_idx % VIRTIO_QUEUE_SIZE].id,
                      (unsigned)g_tx_used->ring[g_tx_used_idx % VIRTIO_QUEUE_SIZE].len);
    }

    uint16_t used_idx = g_rx_used->idx;
    if (used_idx == g_rx_used_idx)
        return 0;

    if (!g_rx_debug_once) {
        g_rx_debug_once = 1;
        serial_printf("[VIRTIO] RX used idx=%u\n", (unsigned)used_idx);
    }

    VirtioUsedElem elem = g_rx_used->ring[g_rx_used_idx % VIRTIO_QUEUE_SIZE];
    ++g_rx_used_idx;

    uint16_t desc_id = (uint16_t)elem.id;
    if ((desc_id & 1u) || desc_id >= VIRTIO_QUEUE_SIZE)
        return 0;

    if (elem.len <= VIRTIO_NET_HDR_SIZE) {
        serial_printf("[VIRTIO] RX DMA short frame len=%u desc=%u\n",
                      (unsigned)elem.len, (unsigned)desc_id);
        g_rx_avail->ring[g_rx_avail_idx % VIRTIO_QUEUE_SIZE] = desc_id;
        ++g_rx_avail_idx;
        g_rx_avail->idx = g_rx_avail_idx;
        vw16(16, 0);
        return 0;
    }

    uint16_t frame_len = (uint16_t)(elem.len - VIRTIO_NET_HDR_SIZE);
    uint16_t copy = frame_len > max_len ? max_len : frame_len;
    uint16_t chain = (uint16_t)(desc_id / 2u);
    kmemcpy(buf_out,
            g_rx_buf + (size_t)chain * VIRTIO_BUF_SIZE,
            copy);

    g_rx_avail->ring[g_rx_avail_idx % VIRTIO_QUEUE_SIZE] = desc_id;
    ++g_rx_avail_idx;
    g_rx_avail->idx = g_rx_avail_idx;
    vw16(16, 0);

    ++g_rx_packets;
    return (int)copy;
}

uint64_t virtio_net_tx_packets(void)
{
    return g_tx_packets;
}

uint64_t virtio_net_rx_packets(void)
{
    return g_rx_packets;
}
