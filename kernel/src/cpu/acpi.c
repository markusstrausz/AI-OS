#include "cpu/acpi.h"
#include "drivers/io.h"
#include "drivers/serial.h"
#include "lib/kstring.h"
#include "mm/vmm.h"

typedef struct __attribute__((packed)) {
    char     sig[8];
    uint8_t  checksum;
    char     oem_id[6];
    uint8_t  revision;
    uint32_t rsdt_addr;
    uint32_t length;
    uint64_t xsdt_addr;
    uint8_t  ext_checksum;
    uint8_t  rsvd[3];
} AcpiRsdp;

typedef struct __attribute__((packed)) {
    char     sig[4];
    uint32_t length;
    uint8_t  revision;
    uint8_t  checksum;
    char     oem_id[6];
    char     oem_table[8];
    uint32_t oem_rev;
    uint32_t creator_id;
    uint32_t creator_rev;
} AcpiSdtHdr;

typedef struct __attribute__((packed)) {
    uint8_t  addr_space;
    uint8_t  bit_width;
    uint8_t  bit_offset;
    uint8_t  access_size;
    uint64_t address;
} AcpiGas;

static int      g_acpi_ok = 0;
static char     g_oem[8] = "";
static uint16_t g_pm1a_cnt = 0;
static uint16_t g_pm1b_cnt = 0;
static uint8_t  g_slp_typa = 5;
static uint8_t  g_slp_typb = 5;
static int      g_has_s5 = 0;
static int      g_has_reset = 0;
static AcpiGas  g_reset_reg;
static uint8_t  g_reset_val = 0;

static const void *acpi_map(uint64_t addr, size_t len)
{
    if (!addr) return 0;
    if (addr >= 0xFFFF800000000000ULL)
        return (const void *)(uintptr_t)addr;
    return (const void *)(uintptr_t)vmm_map_mmio(addr, len < 4096u ? 4096u : len);
}

static uint32_t read_u32_unaligned(const void *p)
{
    uint32_t v = 0;
    kmemcpy(&v, p, 4);
    return v;
}

static uint64_t read_u64_unaligned(const void *p)
{
    uint64_t v = 0;
    kmemcpy(&v, p, 8);
    return v;
}

static void parse_dsdt_s5(uint64_t dsdt_phys)
{
    if (!dsdt_phys) return;
    const AcpiSdtHdr *hdr = (const AcpiSdtHdr *)acpi_map(dsdt_phys, 4096u);
    if (!hdr || kmemcmp(hdr->sig, "DSDT", 4) != 0 || hdr->length < 36u || hdr->length > 524288u)
        return;

    const uint8_t *aml = (const uint8_t *)acpi_map(dsdt_phys, hdr->length);
    if (!aml) return;

    uint32_t len = hdr->length;
    for (uint32_t i = 36u; i + 8u < len; ++i) {
        if (aml[i] == '_' && aml[i + 1] == 'S' && aml[i + 2] == '5' && aml[i + 3] == '_') {
            /* AML NameOp(0x08) "_S5_" PackageOp(0x12) PkgLength NumElements Type/Byte... */
            uint32_t j = i + 4u;
            if (aml[j] != 0x12u) continue;
            j++;
            uint8_t pkgl = aml[j++];
            uint32_t skip = (pkgl >> 6) & 0x03u;
            j += skip;
            if (j + 2u >= len) continue;
            j++; /* NumElements */
            if (aml[j] == 0x0Au) { j++; g_slp_typa = aml[j++]; }
            else if (aml[j] <= 1u) { g_slp_typa = aml[j++]; }
            if (j < len) {
                if (aml[j] == 0x0Au) { j++; g_slp_typb = aml[j++]; }
                else if (aml[j] <= 1u) { g_slp_typb = aml[j++]; }
            }
            g_has_s5 = 1;
            return;
        }
    }
}

static void parse_fadt(uint64_t fadt_phys)
{
    const AcpiSdtHdr *hdr = (const AcpiSdtHdr *)acpi_map(fadt_phys, 512u);
    if (!hdr || hdr->length < 116u) return;
    const uint8_t *f = (const uint8_t *)hdr;

    kmemcpy(g_oem, hdr->oem_id, 6);
    g_oem[6] = '\0';

    uint32_t dsdt32 = read_u32_unaligned(f + 40);
    g_pm1a_cnt = (uint16_t)read_u32_unaligned(f + 64);
    g_pm1b_cnt = (uint16_t)read_u32_unaligned(f + 68);
    uint32_t flags = read_u32_unaligned(f + 112);

    uint64_t dsdt = dsdt32;
    if (hdr->length >= 148u) {
        uint64_t xdsdt = read_u64_unaligned(f + 140);
        if (xdsdt) dsdt = xdsdt;
    }
    parse_dsdt_s5(dsdt);

    if (hdr->length >= 129u && (flags & (1u << 10))) {
        kmemcpy(&g_reset_reg, f + 116, sizeof(AcpiGas));
        g_reset_val = f[128];
        if (g_reset_reg.address)
            g_has_reset = 1;
    }
    g_acpi_ok = 1;
}

void acpi_init(uint64_t rsdp_addr)
{
    g_acpi_ok = 0;
    if (!rsdp_addr) {
        serial_puts("[ACPI] No RSDP provided by bootloader\n");
        return;
    }

    const AcpiRsdp *rsdp = (const AcpiRsdp *)acpi_map(rsdp_addr, 64u);
    if (!rsdp || kmemcmp(rsdp->sig, "RSD PTR ", 8) != 0) {
        serial_puts("[ACPI] Invalid RSDP signature\n");
        return;
    }

    uint64_t sdt_phys = rsdp->rsdt_addr;
    int is_xsdt = 0;
    if (rsdp->revision >= 2u && rsdp->xsdt_addr != 0) {
        sdt_phys = rsdp->xsdt_addr;
        is_xsdt = 1;
    }

    const AcpiSdtHdr *sdt = (const AcpiSdtHdr *)acpi_map(sdt_phys, 4096u);
    if (!sdt || sdt->length < sizeof(AcpiSdtHdr) || sdt->length > 65536u) {
        serial_puts("[ACPI] Unreadable RSDT/XSDT\n");
        return;
    }

    uint32_t entries = (sdt->length - (uint32_t)sizeof(AcpiSdtHdr)) / (is_xsdt ? 8u : 4u);
    const uint8_t *ptrs = (const uint8_t *)sdt + sizeof(AcpiSdtHdr);
    for (uint32_t i = 0; i < entries; ++i) {
        uint64_t tp = is_xsdt ? read_u64_unaligned(ptrs + i * 8u)
                              : (uint64_t)read_u32_unaligned(ptrs + i * 4u);
        if (!tp) continue;
        const AcpiSdtHdr *th = (const AcpiSdtHdr *)acpi_map(tp, 512u);
        if (!th) continue;
        if (kmemcmp(th->sig, "FACP", 4) == 0) {
            parse_fadt(tp);
            break;
        }
    }

    serial_printf("[ACPI] %s OEM='%s' PM1a=0x%x S5=%u(%d) Reset=%d\n",
                  g_acpi_ok ? "Ready" : "Partial",
                  g_oem[0] ? g_oem : "none",
                  (unsigned)g_pm1a_cnt,
                  (unsigned)g_slp_typa, g_has_s5, g_has_reset);
}

int acpi_is_ready(void)      { return g_acpi_ok; }
const char *acpi_oem_id(void){ return g_oem[0] ? g_oem : "none"; }
uint16_t acpi_pm1a_cnt(void) { return g_pm1a_cnt; }
uint8_t acpi_slp_typa(void)  { return g_slp_typa; }

int acpi_poweroff(void)
{
    if (!g_acpi_ok || !g_pm1a_cnt)
        return -1;
    uint16_t val_a = (uint16_t)(((uint16_t)g_slp_typa << 10) | (1u << 13));
    outw(g_pm1a_cnt, val_a);
    if (g_pm1b_cnt) {
        uint16_t val_b = (uint16_t)(((uint16_t)g_slp_typb << 10) | (1u << 13));
        outw(g_pm1b_cnt, val_b);
    }
    return 0;
}

int acpi_reset(void)
{
    if (!g_acpi_ok || !g_has_reset || !g_reset_reg.address)
        return -1;
    if (g_reset_reg.addr_space == 1u) { /* System I/O */
        outb((uint16_t)g_reset_reg.address, g_reset_val);
        return 0;
    } else if (g_reset_reg.addr_space == 0u) { /* System Memory */
        volatile uint8_t *m = (volatile uint8_t *)acpi_map(g_reset_reg.address, 4096u);
        if (m) {
            *m = g_reset_val;
            return 0;
        }
    }
    return -1;
}
