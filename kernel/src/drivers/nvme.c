#include "fs/diskguard.h"
#include "drivers/nvme.h"
#include "drivers/pci.h"
#include "drivers/serial.h"
#include "lib/kstring.h"
#include "mm/pmm.h"
#include "mm/vmm.h"

#define NVME_Q_DEPTH 64

typedef struct __attribute__((packed)) {
    uint32_t cdw0;
    uint32_t nsid;
    uint64_t rsvd;
    uint64_t mptr;
    uint64_t prp1;
    uint64_t prp2;
    uint32_t cdw10;
    uint32_t cdw11;
    uint32_t cdw12;
    uint32_t cdw13;
    uint32_t cdw14;
    uint32_t cdw15;
} NvmeSqe;

typedef struct __attribute__((packed)) {
    uint32_t cdw0;
    uint32_t rsvd;
    uint16_t sq_head;
    uint16_t sq_id;
    uint16_t cid;
    uint16_t status;
} NvmeCqe;

static volatile uint8_t *g_mmio = 0;
static uint32_t g_dstrd = 4;
static int      g_ready = 0;
static char     g_model[48] = "NVMe Namespace 1";
static uint64_t g_sectors = 0;
static uint32_t g_sec_bytes = 512;

static NvmeSqe *g_asq = 0;
static NvmeCqe *g_acq = 0;
static uint64_t g_asq_phys = 0, g_acq_phys = 0;
static uint16_t g_asq_tail = 0, g_acq_head = 0, g_acq_phase = 1;

static NvmeSqe *g_isq = 0;
static NvmeCqe *g_icq = 0;
static uint64_t g_isq_phys = 0, g_icq_phys = 0;
static uint16_t g_isq_tail = 0, g_icq_head = 0, g_icq_phase = 1;

static uint8_t *g_dma = 0;
static uint64_t g_dma_phys = 0;
static uint16_t g_cid = 1;

static inline uint32_t nv_r32(uint32_t off) { return *(volatile uint32_t *)(g_mmio + off); }
static inline void     nv_w32(uint32_t off, uint32_t v) { *(volatile uint32_t *)(g_mmio + off) = v; }
static inline uint64_t nv_r64(uint32_t off) { return *(volatile uint64_t *)(g_mmio + off); }
static inline void     nv_w64(uint32_t off, uint64_t v) { *(volatile uint64_t *)(g_mmio + off) = v; }

static void ring_sq_db(uint16_t qid, uint16_t val)
{
    nv_w32(0x1000u + (uint32_t)(2u * qid) * g_dstrd, val);
}

static void ring_cq_db(uint16_t qid, uint16_t val)
{
    nv_w32(0x1000u + (uint32_t)(2u * qid + 1u) * g_dstrd, val);
}

static int submit_sync(NvmeSqe *sq, volatile NvmeCqe *cq, uint64_t sq_phys, uint64_t cq_phys,
                       uint16_t qid, uint16_t *sq_tail, uint16_t *cq_head, uint16_t *cq_phase,
                       const NvmeSqe *cmd)
{
    (void)sq_phys; (void)cq_phys;
    uint16_t idx = *sq_tail;
    NvmeSqe c = *cmd;
    uint16_t cid = g_cid++;
    c.cdw0 = (c.cdw0 & 0xFFFFu) | ((uint32_t)cid << 16);
    sq[idx] = c;
    *sq_tail = (uint16_t)((idx + 1u) % NVME_Q_DEPTH);
    __asm__ volatile("mfence" ::: "memory");
    ring_sq_db(qid, *sq_tail);

    for (uint32_t spin = 0; spin < 5000000u; ++spin) {
        uint16_t st = cq[*cq_head].status;
        if ((st & 1u) == *cq_phase) {
            uint16_t code = (uint16_t)(st >> 1);
            *cq_head = (uint16_t)((*cq_head + 1u) % NVME_Q_DEPTH);
            if (*cq_head == 0) *cq_phase ^= 1u;
            ring_cq_db(qid, *cq_head);
            return (code == 0) ? 0 : -1;
        }
        __asm__ volatile("pause");
    }
    return -1;
}

int nvme_init(void)
{
    g_ready = 0;
    const PciDevice *dev = pci_find_class(0x01, 0x08, 0x02);
    if (!dev) return -1;

    pci_enable_bus_master(dev);
    uint64_t bar0 = pci_get_bar(dev, 0, 0);
    if (!bar0) return -1;

    g_mmio = (volatile uint8_t *)(uintptr_t)vmm_map_mmio(bar0, 0x10000);
    if (!g_mmio) return -1;

    uint64_t cap = nv_r64(0x00);
    uint32_t dstrd_pow = (uint32_t)((cap >> 32) & 0xFu);
    g_dstrd = 4u << dstrd_pow;

    /* Disable controller and wait RDY=0 */
    uint32_t cc = nv_r32(0x14);
    nv_w32(0x14, cc & ~1u);
    for (uint32_t i = 0; i < 2000000u && (nv_r32(0x1C) & 1u); ++i) __asm__ volatile("pause");
    if (nv_r32(0x1C) & 1u) return -1;

    g_asq_phys = pmm_alloc_page();
    g_acq_phys = pmm_alloc_page();
    g_isq_phys = pmm_alloc_page();
    g_icq_phys = pmm_alloc_page();
    g_dma_phys = pmm_alloc_page();
    if (!g_asq_phys || !g_acq_phys || !g_isq_phys || !g_icq_phys || !g_dma_phys) return -1;

    g_asq = (NvmeSqe *)(uintptr_t)phys_to_virt(g_asq_phys);
    g_acq = (NvmeCqe *)(uintptr_t)phys_to_virt(g_acq_phys);
    g_isq = (NvmeSqe *)(uintptr_t)phys_to_virt(g_isq_phys);
    g_icq = (NvmeCqe *)(uintptr_t)phys_to_virt(g_icq_phys);
    g_dma = (uint8_t *)(uintptr_t)phys_to_virt(g_dma_phys);

    kmemset(g_asq, 0, PAGE_SIZE);
    kmemset(g_acq, 0, PAGE_SIZE);
    kmemset(g_isq, 0, PAGE_SIZE);
    kmemset(g_icq, 0, PAGE_SIZE);

    g_asq_tail = 0; g_acq_head = 0; g_acq_phase = 1;
    g_isq_tail = 0; g_icq_head = 0; g_icq_phase = 1;

    nv_w32(0x24, ((NVME_Q_DEPTH - 1u) << 16) | (NVME_Q_DEPTH - 1u));
    nv_w64(0x28, g_asq_phys);
    nv_w64(0x30, g_acq_phys);

    /* IOSQES=6 (64B), IOCQES=4 (16B), EN=1 */
    nv_w32(0x14, (4u << 20) | (6u << 16) | 1u);
    for (uint32_t i = 0; i < 2000000u && !(nv_r32(0x1C) & 1u); ++i) __asm__ volatile("pause");
    if (!(nv_r32(0x1C) & 1u)) return -1;

    /* Identify Controller (CNS=1) */
    NvmeSqe cmd;
    kmemset(&cmd, 0, sizeof(cmd));
    cmd.cdw0 = 0x06;
    cmd.prp1 = g_dma_phys;
    cmd.cdw10 = 1;
    if (submit_sync(g_asq, g_acq, g_asq_phys, g_acq_phys, 0, &g_asq_tail, &g_acq_head, &g_acq_phase, &cmd) == 0) {
        char tmp[41];
        kmemcpy(tmp, g_dma + 24, 40);
        tmp[40] = '\0';
        int end = 39;
        while (end >= 0 && tmp[end] == ' ') tmp[end--] = '\0';
        if (tmp[0]) kstrncpy(g_model, tmp, sizeof(g_model));
    }

    /* Identify Namespace 1 (CNS=0) */
    kmemset(&cmd, 0, sizeof(cmd));
    cmd.cdw0 = 0x06;
    cmd.nsid = 1;
    cmd.prp1 = g_dma_phys;
    cmd.cdw10 = 0;
    if (submit_sync(g_asq, g_acq, g_asq_phys, g_acq_phys, 0, &g_asq_tail, &g_acq_head, &g_acq_phase, &cmd) != 0)
        return -1;

    uint64_t nsze = 0;
    kmemcpy(&nsze, g_dma, 8);
    uint8_t flbas = g_dma[26] & 0x0Fu;
    uint8_t lbads = g_dma[128 + (uint32_t)flbas * 4u + 2u];
    g_sec_bytes = (lbads >= 9 && lbads <= 12) ? (1u << lbads) : 512u;
    g_sectors = nsze * (g_sec_bytes / 512u);

    /* Create I/O CQ #1 */
    kmemset(&cmd, 0, sizeof(cmd));
    cmd.cdw0 = 0x05;
    cmd.prp1 = g_icq_phys;
    cmd.cdw10 = ((NVME_Q_DEPTH - 1u) << 16) | 1u;
    cmd.cdw11 = 1u; /* physically contiguous */
    if (submit_sync(g_asq, g_acq, g_asq_phys, g_acq_phys, 0, &g_asq_tail, &g_acq_head, &g_acq_phase, &cmd) != 0)
        return -1;

    /* Create I/O SQ #1 */
    kmemset(&cmd, 0, sizeof(cmd));
    cmd.cdw0 = 0x01;
    cmd.prp1 = g_isq_phys;
    cmd.cdw10 = ((NVME_Q_DEPTH - 1u) << 16) | 1u;
    cmd.cdw11 = (1u << 16) | 1u; /* CQID=1, PC=1 */
    if (submit_sync(g_asq, g_acq, g_asq_phys, g_acq_phys, 0, &g_asq_tail, &g_acq_head, &g_acq_phase, &cmd) != 0)
        return -1;

    g_ready = 1;
    serial_printf("[NVME] Controller ready: '%s' (%llu MiB, %uB LBA)\n",
                  g_model, (unsigned long long)((g_sectors * 512ULL) / (1024ULL * 1024ULL)),
                  (unsigned)g_sec_bytes);
    return 0;
}

int         nvme_is_ready(void)     { return g_ready; }
const char *nvme_model(void)        { return g_model; }
uint64_t    nvme_sector_count(void) { return g_sectors; }

int nvme_read_sectors(uint64_t lba, uint32_t count, void *buf)
{
    if (!g_ready || !buf || count == 0 || g_sec_bytes != 512u) return -1;
    uint8_t *dst = (uint8_t *)buf;
    while (count > 0) {
        uint32_t chunk = (count > 8u) ? 8u : count;
        NvmeSqe cmd;
        kmemset(&cmd, 0, sizeof(cmd));
        cmd.cdw0  = 0x02; /* Read */
        cmd.nsid  = 1;
        cmd.prp1  = g_dma_phys;
        cmd.cdw10 = (uint32_t)(lba & 0xFFFFFFFFULL);
        cmd.cdw11 = (uint32_t)(lba >> 32);
        cmd.cdw12 = chunk - 1u;
        if (submit_sync(g_isq, g_icq, g_isq_phys, g_icq_phys, 1, &g_isq_tail, &g_icq_head, &g_icq_phase, &cmd) != 0)
            return -1;
        kmemcpy(dst, g_dma, (size_t)chunk * 512u);
        dst   += chunk * 512u;
        lba   += chunk;
        count -= chunk;
    }
    return 0;
}

int nvme_write_sectors(uint64_t lba, uint32_t count, const void *buf)
{
    if (!g_ready || !buf || count == 0 || g_sec_bytes != 512u || !diskguard_allows(lba, count)) return -1;
    const uint8_t *src = (const uint8_t *)buf;
    while (count > 0) {
        uint32_t chunk = (count > 8u) ? 8u : count;
        kmemcpy(g_dma, src, (size_t)chunk * 512u);
        NvmeSqe cmd;
        kmemset(&cmd, 0, sizeof(cmd));
        cmd.cdw0  = 0x01; /* Write */
        cmd.nsid  = 1;
        cmd.prp1  = g_dma_phys;
        cmd.cdw10 = (uint32_t)(lba & 0xFFFFFFFFULL);
        cmd.cdw11 = (uint32_t)(lba >> 32);
        cmd.cdw12 = chunk - 1u;
        if (submit_sync(g_isq, g_icq, g_isq_phys, g_icq_phys, 1, &g_isq_tail, &g_icq_head, &g_icq_phase, &cmd) != 0)
            return -1;
        src   += chunk * 512u;
        lba   += chunk;
        count -= chunk;
    }
    return 0;
}
