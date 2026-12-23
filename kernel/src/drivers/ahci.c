#include "drivers/ahci.h"
#include "drivers/pci.h"
#include "drivers/serial.h"
#include "fs/diskguard.h"
#include "fs/fat32.h"
#include "fs/vfs.h"
#include "mm/heap.h"
#include "lib/kstring.h"
#include "lib/sync.h"
#include "mm/pmm.h"
#include "mm/vmm.h"

#define HBA_PORT_IPM_ACTIVE 1u
#define HBA_PORT_DET_PRESENT 3u
#define SATA_SIG_ATA 0x00000101u

#define HBA_PxCMD_ST  (1u << 0)
#define HBA_PxCMD_FRE (1u << 4)
#define HBA_PxCMD_FR  (1u << 14)
#define HBA_PxCMD_CR  (1u << 15)

#define ATA_CMD_READ_DMA_EXT  0x25
#define ATA_CMD_WRITE_DMA_EXT 0x35
#define ATA_CMD_FLUSH_EXT     0xEA
#define ATA_CMD_IDENTIFY      0xEC

#define FIS_TYPE_REG_H2D      0x27

typedef struct __attribute__((packed)) {
    uint8_t  fis_type;
    uint8_t  pmport : 4;
    uint8_t  rsv0   : 3;
    uint8_t  c      : 1;
    uint8_t  command;
    uint8_t  featurel;

    uint8_t  lba0;
    uint8_t  lba1;
    uint8_t  lba2;
    uint8_t  device;

    uint8_t  lba3;
    uint8_t  lba4;
    uint8_t  lba5;
    uint8_t  featureh;

    uint8_t  countl;
    uint8_t  counth;
    uint8_t  icc;
    uint8_t  control;

    uint8_t  rsv1[4];
} FisRegH2D;

typedef struct __attribute__((packed)) {
    uint8_t  cfl    : 5;
    uint8_t  a      : 1;
    uint8_t  w      : 1;
    uint8_t  p      : 1;
    uint8_t  r      : 1;
    uint8_t  b      : 1;
    uint8_t  c      : 1;
    uint8_t  rsv0   : 1;
    uint8_t  pmp    : 4;
    uint16_t prdtl;
    uint32_t prdbc;
    uint32_t ctba;
    uint32_t ctbau;
    uint32_t rsv1[4];
} HbaCmdHeader;

typedef struct __attribute__((packed)) {
    uint32_t dba;
    uint32_t dbau;
    uint32_t rsv0;
    uint32_t dbc; /* bit 31 = interrupt on completion, bits 0..21 = byte_count - 1 */
} HbaPrdtEntry;

typedef struct __attribute__((packed)) {
    uint8_t      cfis[64];
    uint8_t      acmd[16];
    uint8_t      rsv[48];
    HbaPrdtEntry prdt[1];
} HbaCmdTable;

static volatile uint8_t *g_abar = 0;
static volatile uint8_t *g_port = 0;
static int g_ahci_ready = 0;
static uint64_t g_sectors = 0;
static char g_model[48] = "None";

static uint64_t g_cmd_page_phys = 0;
static uint8_t *g_cmd_page_virt = 0;
static uint64_t g_dma_phys = 0; /* 16 contiguous pages = 64 KiB DMA buffer */
static uint8_t *g_dma_virt = 0;
static Spinlock g_ahci_lock = {0};

static inline uint32_t port_read(uint32_t off)
{
    return *(volatile uint32_t *)(g_port + off);
}

static inline void port_write(uint32_t off, uint32_t val)
{
    *(volatile uint32_t *)(g_port + off) = val;
}

static void stop_port_cmd(void)
{
    uint32_t cmd = port_read(0x18);
    cmd &= ~HBA_PxCMD_ST;
    cmd &= ~HBA_PxCMD_FRE;
    port_write(0x18, cmd);

    for (int i = 0; i < 500000; ++i) {
        uint32_t c = port_read(0x18);
        if ((c & (HBA_PxCMD_CR | HBA_PxCMD_FR)) == 0)
            break;
        __asm__ volatile("pause");
    }
}

static void start_port_cmd(void)
{
    for (int i = 0; i < 500000; ++i) {
        if ((port_read(0x18) & HBA_PxCMD_CR) == 0)
            break;
        __asm__ volatile("pause");
    }
    uint32_t cmd = port_read(0x18);
    cmd |= HBA_PxCMD_FRE;
    cmd |= HBA_PxCMD_ST;
    port_write(0x18, cmd);
}

static int ahci_exec_cmd(uint8_t ata_cmd, uint64_t lba, uint16_t count, int write, uint32_t byte_len)
{
    /* Wait until port is not busy (BSY | DRQ) */
    for (int i = 0; i < 1000000; ++i) {
        if ((port_read(0x20) & 0x88u) == 0)
            break;
        __asm__ volatile("pause");
    }
    if (port_read(0x20) & 0x88u)
        return -1;

    port_write(0x10, 0xFFFFFFFFu); /* Clear IS */
    port_write(0x30, 0xFFFFFFFFu); /* Clear SERR */

    /* Layout inside g_cmd_page: [0..1023] CmdList, [1024..1279] RecvFIS, [2048..] CmdTable */
    HbaCmdHeader *hdr = (HbaCmdHeader *)(g_cmd_page_virt);
    HbaCmdTable  *tbl = (HbaCmdTable *)(g_cmd_page_virt + 2048);
    kmemset(hdr, 0, sizeof(*hdr));
    kmemset(tbl, 0, sizeof(*tbl));

    hdr->cfl   = sizeof(FisRegH2D) / 4;
    hdr->w     = write ? 1 : 0;
    hdr->prdtl = (byte_len > 0) ? 1 : 0;

    uint64_t tbl_phys = g_cmd_page_phys + 2048;
    hdr->ctba  = (uint32_t)(tbl_phys & 0xFFFFFFFFu);
    hdr->ctbau = (uint32_t)(tbl_phys >> 32);

    if (byte_len > 0) {
        tbl->prdt[0].dba  = (uint32_t)(g_dma_phys & 0xFFFFFFFFu);
        tbl->prdt[0].dbau = (uint32_t)(g_dma_phys >> 32);
        tbl->prdt[0].dbc  = (byte_len - 1u);
    }

    FisRegH2D *fis = (FisRegH2D *)tbl->cfis;
    fis->fis_type = FIS_TYPE_REG_H2D;
    fis->c        = 1;
    fis->command  = ata_cmd;
    fis->lba0     = (uint8_t)(lba & 0xFFu);
    fis->lba1     = (uint8_t)((lba >> 8) & 0xFFu);
    fis->lba2     = (uint8_t)((lba >> 16) & 0xFFu);
    fis->device   = (ata_cmd == ATA_CMD_IDENTIFY || ata_cmd == ATA_CMD_FLUSH_EXT) ? 0 : (1u << 6);
    fis->lba3     = (uint8_t)((lba >> 24) & 0xFFu);
    fis->lba4     = (uint8_t)((lba >> 32) & 0xFFu);
    fis->lba5     = (uint8_t)((lba >> 40) & 0xFFu);
    fis->countl   = (uint8_t)(count & 0xFFu);
    fis->counth   = (uint8_t)((count >> 8) & 0xFFu);

    port_write(0x38, 1u); /* Issue slot 0 via CI */

    for (int i = 0; i < 4000000; ++i) {
        uint32_t ci = port_read(0x38);
        if ((ci & 1u) == 0) {
            if (port_read(0x10) & (1u << 30)) /* Task File Error */
                return -2;
            if (port_read(0x20) & 0x01u)
                return -3;
            return 0;
        }
        __asm__ volatile("pause");
    }
    return -4;
}

int ahci_init(void)
{
    g_ahci_ready = 0;
    const PciDevice *dev = pci_find_class(0x01, 0x06, 0x01);
    if (!dev)
        dev = pci_find_class(0x01, 0x06, -1);
    if (!dev) {
        serial_puts("[AHCI] No SATA AHCI controller found\n");
        return -1;
    }

    pci_enable_bus_master(dev);
    uint64_t abar_phys = pci_get_bar(dev, 5, 0);
    if (!abar_phys) {
        serial_puts("[AHCI] Invalid BAR5 ABAR\n");
        return -1;
    }

    uint64_t abar_virt = vmm_map_mmio(abar_phys, 0x2000);
    if (!abar_virt)
        return -1;
    g_abar = (volatile uint8_t *)(uintptr_t)abar_virt;

    /* Enable AHCI mode in GHC */
    volatile uint32_t *ghc = (volatile uint32_t *)(g_abar + 0x04);
    *ghc |= (1u << 31);

    uint32_t pi = *(volatile uint32_t *)(g_abar + 0x0C);
    for (int p = 0; p < 32; ++p) {
        if (!(pi & (1u << p)))
            continue;
        volatile uint8_t *port = g_abar + 0x100 + p * 0x80;
        uint32_t ssts = *(volatile uint32_t *)(port + 0x28);
        uint8_t det = (uint8_t)(ssts & 0x0Fu);
        uint8_t ipm = (uint8_t)((ssts >> 8) & 0x0Fu);
        if (det != HBA_PORT_DET_PRESENT || ipm != HBA_PORT_IPM_ACTIVE)
            continue;

        uint32_t sig = *(volatile uint32_t *)(port + 0x24);
        if (sig != SATA_SIG_ATA)
            continue;

        g_port = port;
        break;
    }

    if (!g_port) {
        serial_puts("[AHCI] Controller present, no active SATA disk attached\n");
        return -1;
    }

    g_cmd_page_phys = pmm_alloc_page();
    g_dma_phys      = pmm_alloc_pages(16); /* 64 KiB DMA bounce buffer */
    if (!g_cmd_page_phys || !g_dma_phys)
        return -1;

    g_cmd_page_virt = (uint8_t *)(uintptr_t)phys_to_virt(g_cmd_page_phys);
    g_dma_virt      = (uint8_t *)(uintptr_t)phys_to_virt(g_dma_phys);

    stop_port_cmd();

    uint64_t clb = g_cmd_page_phys;
    uint64_t fb  = g_cmd_page_phys + 1024;
    port_write(0x00, (uint32_t)(clb & 0xFFFFFFFFu));
    port_write(0x04, (uint32_t)(clb >> 32));
    port_write(0x08, (uint32_t)(fb & 0xFFFFFFFFu));
    port_write(0x0C, (uint32_t)(fb >> 32));
    port_write(0x30, 0xFFFFFFFFu);
    port_write(0x10, 0xFFFFFFFFu);

    start_port_cmd();

    if (ahci_exec_cmd(ATA_CMD_IDENTIFY, 0, 1, 0, 512) != 0) {
        serial_puts("[AHCI] ATA IDENTIFY failed\n");
        return -1;
    }

    const uint16_t *id = (const uint16_t *)g_dma_virt;
    uint64_t lba48 = ((uint64_t)id[103] << 48) | ((uint64_t)id[102] << 32)
                   | ((uint64_t)id[101] << 16) | (uint64_t)id[100];
    uint32_t lba28 = ((uint32_t)id[61] << 16) | (uint32_t)id[60];
    g_sectors = lba48 ? lba48 : (uint64_t)lba28;

    /* Swap ATA model string byte pairs (words 27..46) */
    int mpos = 0;
    for (int w = 27; w <= 46 && mpos + 2 < (int)sizeof(g_model); ++w) {
        g_model[mpos++] = (char)(id[w] >> 8);
        g_model[mpos++] = (char)(id[w] & 0xFF);
    }
    g_model[mpos] = '\0';
    while (mpos > 0 && g_model[mpos - 1] == ' ')
        g_model[--mpos] = '\0';

    g_ahci_ready = 1;
    serial_printf("[AHCI] Disk ready: '%s' (%llu MiB, %llu sectors)\n",
                  g_model,
                  (unsigned long long)((g_sectors * 512ULL) / (1024ULL * 1024ULL)),
                  (unsigned long long)g_sectors);
    return 0;
}

int ahci_is_ready(void)           { return g_ahci_ready; }
uint64_t ahci_sector_count(void)  { return g_sectors; }
const char *ahci_model(void)      { return g_model; }

int ahci_read_sectors(uint64_t lba, uint32_t count, void *buf)
{
    if (!g_ahci_ready || !buf || count == 0 || count > 128)
        return -1;
    uint64_t flags = spinlock_acquire(&g_ahci_lock);
    int rc = ahci_exec_cmd(ATA_CMD_READ_DMA_EXT, lba, (uint16_t)count, 0, count * 512u);
    if (rc == 0)
        kmemcpy(buf, g_dma_virt, (size_t)count * 512u);
    spinlock_release(&g_ahci_lock, flags);
    return rc;
}

int ahci_write_sectors(uint64_t lba, uint32_t count, const void *buf)
{
    if (!g_ahci_ready || !buf || count == 0 || count > 128 || !diskguard_allows(lba, count))
        return -1;
    uint64_t flags = spinlock_acquire(&g_ahci_lock);
    kmemcpy(g_dma_virt, buf, (size_t)count * 512u);
    int rc = ahci_exec_cmd(ATA_CMD_WRITE_DMA_EXT, lba, (uint16_t)count, 1, count * 512u);
    if (rc == 0)
        (void)ahci_exec_cmd(ATA_CMD_FLUSH_EXT, 0, 0, 0, 0);
    spinlock_release(&g_ahci_lock, flags);
    return rc;
}

/* --- Persistent VFS Store at Disk LBA 2048 (64 sectors = 32 KiB) --- */
#define AIOS_DISK_LBA      2048ULL
#define AIOS_DISK_SECTORS  64u
#define AIOS_DISK_MAGIC    0x53464F41u /* "AOFS" */
#define AIOS_MAX_PERSIST   16

typedef struct __attribute__((packed)) {
    char     path[64];
    uint32_t size;
    uint32_t offset;
} DiskVfsEntry;

typedef struct __attribute__((packed)) {
    uint32_t     magic;
    uint32_t     count;
    uint32_t     data_bytes;
    uint32_t     checksum;
    DiskVfsEntry entries[AIOS_MAX_PERSIST];
} DiskVfsHeader;

static uint32_t simple_sum(const uint8_t *p, size_t n)
{
    uint32_t s = 0x12345678u;
    for (size_t i = 0; i < n; ++i)
        s = (s * 33u) ^ p[i];
    return s;
}

int ahci_vfs_sync(void)
{
    if (!g_ahci_ready)
        return -1;

    if (fat32_is_mounted()) {
        if (fat32_disk_volume() != 0 || !fat32v_writable(0)) return -1; /* only for our own built-in disk */
        fat32_mkdir("/home");
        VfsNode *nodes[VFS_MAX_CHILDREN];
        int n = vfs_list("/home", nodes, VFS_MAX_CHILDREN);
        int saved = 0;
        for (int i = 0; i < n; ++i) {
            if (nodes[i]->type != VFS_FILE)
                continue;
            char fpath[96];
            ksnprintf(fpath, sizeof(fpath), "/home/%s", nodes[i]->name);
            if (fat32_write_file(fpath, nodes[i]->data, nodes[i]->size) == 0)
                ++saved;
        }
        serial_printf("[AHCI] Synced %d /home file(s) to FAT32 (/disk/home)\n", saved);
        return 0;
    }

    if (g_sectors < AIOS_DISK_LBA + AIOS_DISK_SECTORS)
        return -1;

    /* Safety: only where our own store already is. Everything else may be somebody's data. */
    uint8_t lba_check[512];
    if (fat32v_is_mounted(0) || ahci_read_sectors(AIOS_DISK_LBA, 1, lba_check) != 0)
        return -1;
    if (((const DiskVfsHeader *)lba_check)->magic != AIOS_DISK_MAGIC) {
        serial_puts("[AHCI] No MariniOS store on this disk, not writing; run 'format fat32'\n");
        return -1;
    }

    static uint8_t blk[AIOS_DISK_SECTORS * 512u];
    kmemset(blk, 0, sizeof(blk));

    DiskVfsHeader *hdr = (DiskVfsHeader *)blk;
    hdr->magic = AIOS_DISK_MAGIC;

    VfsNode *nodes[VFS_MAX_CHILDREN];
    int n = vfs_list("/home", nodes, VFS_MAX_CHILDREN);
    uint32_t data_off = (uint32_t)sizeof(DiskVfsHeader);
    uint32_t cnt = 0;

    for (int i = 0; i < n && cnt < AIOS_MAX_PERSIST; ++i) {
        if (nodes[i]->type != VFS_FILE)
            continue;
        if (data_off + nodes[i]->size > sizeof(blk))
            break;
        ksnprintf(hdr->entries[cnt].path, sizeof(hdr->entries[cnt].path), "/home/%s", nodes[i]->name);
        hdr->entries[cnt].size   = (uint32_t)nodes[i]->size;
        hdr->entries[cnt].offset = data_off;
        if (nodes[i]->data && nodes[i]->size > 0)
            kmemcpy(blk + data_off, nodes[i]->data, nodes[i]->size);
        data_off += (uint32_t)nodes[i]->size;
        ++cnt;
    }

    hdr->count      = cnt;
    hdr->data_bytes = data_off - (uint32_t)sizeof(DiskVfsHeader);
    hdr->checksum   = simple_sum(blk + sizeof(DiskVfsHeader), hdr->data_bytes);

    diskguard_open(AIOS_DISK_LBA, AIOS_DISK_SECTORS);
    int rc = ahci_write_sectors(AIOS_DISK_LBA, AIOS_DISK_SECTORS, blk);
    diskguard_close();
    if (rc == 0)
        serial_printf("[AHCI] Persisted %u /home file(s) (%u B) to SATA LBA %llu\n",
                      cnt, hdr->data_bytes, (unsigned long long)AIOS_DISK_LBA);
    return rc;
}

int ahci_vfs_load(void)
{
    if (!g_ahci_ready)
        return -1;

    if (fat32_is_mounted()) {
        Fat32DirItem items[24];
        int n = fat32_list("/home", items, 24);
        int loaded = 0;
        for (int i = 0; i < n; ++i) {
            if (items[i].is_dir) continue;
            char src[96], dst[96];
            ksnprintf(src, sizeof(src), "/home/%s", items[i].name);
            ksnprintf(dst, sizeof(dst), "/home/%s", items[i].name);
            uint8_t *buf = 0;
            size_t sz = 0;
            if (fat32_read_file(src, &buf, &sz) == 0 && buf) {
                vfs_write_file(dst, buf, sz);
                kfree(buf);
                ++loaded;
            }
        }
        serial_printf("[AHCI] Loaded %d file(s) from FAT32 /disk/home into /home\n", loaded);
        return loaded;
    }

    if (g_sectors < AIOS_DISK_LBA + AIOS_DISK_SECTORS)
        return -1;

    static uint8_t blk[AIOS_DISK_SECTORS * 512u];
    if (ahci_read_sectors(AIOS_DISK_LBA, AIOS_DISK_SECTORS, blk) != 0)
        return -1;

    const DiskVfsHeader *hdr = (const DiskVfsHeader *)blk;
    if (hdr->magic != AIOS_DISK_MAGIC || hdr->count > AIOS_MAX_PERSIST ||
        sizeof(DiskVfsHeader) + hdr->data_bytes > sizeof(blk)) {
        return -1;
    }
    if (simple_sum(blk + sizeof(DiskVfsHeader), hdr->data_bytes) != hdr->checksum)
        return -1;

    int loaded = 0;
    for (uint32_t i = 0; i < hdr->count; ++i) {
        const DiskVfsEntry *e = &hdr->entries[i];
        if ((size_t)e->offset + e->size > sizeof(blk))
            continue;
        vfs_write_file(e->path, blk + e->offset, e->size);
        ++loaded;
    }
    serial_printf("[AHCI] Loaded %d persistent file(s) from SATA disk into VFS\n", loaded);
    return loaded;
}
