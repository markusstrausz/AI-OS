#include "drivers/pci.h"
#include "drivers/io.h"
#include "drivers/serial.h"

#define PCI_CONFIG_ADDR 0x0CF8
#define PCI_CONFIG_DATA 0x0CFC

static PciDevice g_pci_devs[PCI_MAX_DEVICES];
static int g_pci_count = 0;

uint32_t pci_cfg_read32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset)
{
    uint32_t addr = 0x80000000u
                  | ((uint32_t)bus << 16)
                  | ((uint32_t)(slot & 0x1Fu) << 11)
                  | ((uint32_t)(func & 0x07u) << 8)
                  | (uint32_t)(offset & 0xFCu);
    outl(PCI_CONFIG_ADDR, addr);
    return inl(PCI_CONFIG_DATA);
}

void pci_cfg_write32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint32_t val)
{
    uint32_t addr = 0x80000000u
                  | ((uint32_t)bus << 16)
                  | ((uint32_t)(slot & 0x1Fu) << 11)
                  | ((uint32_t)(func & 0x07u) << 8)
                  | (uint32_t)(offset & 0xFCu);
    outl(PCI_CONFIG_ADDR, addr);
    outl(PCI_CONFIG_DATA, val);
}

uint16_t pci_cfg_read16(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset)
{
    uint32_t v = pci_cfg_read32(bus, slot, func, offset & 0xFCu);
    return (uint16_t)((v >> ((offset & 2u) * 8u)) & 0xFFFFu);
}

void pci_cfg_write16(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint16_t val)
{
    uint32_t cur = pci_cfg_read32(bus, slot, func, offset & 0xFCu);
    uint32_t shift = (offset & 2u) * 8u;
    cur &= ~(0xFFFFu << shift);
    cur |= ((uint32_t)val << shift);
    pci_cfg_write32(bus, slot, func, offset & 0xFCu, cur);
}

static void record_func(uint8_t bus, uint8_t slot, uint8_t func, uint32_t id_reg)
{
    if (g_pci_count >= PCI_MAX_DEVICES)
        return;

    uint32_t class_reg = pci_cfg_read32(bus, slot, func, 0x08);
    uint32_t hdr_reg   = pci_cfg_read32(bus, slot, func, 0x0C);
    uint32_t irq_reg   = pci_cfg_read32(bus, slot, func, 0x3C);

    PciDevice *d = &g_pci_devs[g_pci_count++];
    d->bus         = bus;
    d->slot        = slot;
    d->func        = func;
    d->vendor_id   = (uint16_t)(id_reg & 0xFFFFu);
    d->device_id   = (uint16_t)((id_reg >> 16) & 0xFFFFu);
    d->prog_if     = (uint8_t)((class_reg >> 8) & 0xFFu);
    d->subclass    = (uint8_t)((class_reg >> 16) & 0xFFu);
    d->class_code  = (uint8_t)((class_reg >> 24) & 0xFFu);
    d->header_type = (uint8_t)((hdr_reg >> 16) & 0xFFu);
    d->irq_line    = (uint8_t)(irq_reg & 0xFFu);
}

void pci_scan(void)
{
    g_pci_count = 0;

    for (uint8_t bus = 0; bus < 8; ++bus) {
        for (uint8_t slot = 0; slot < 32; ++slot) {
            uint32_t id0 = pci_cfg_read32(bus, slot, 0, 0x00);
            if ((id0 & 0xFFFFu) == 0xFFFFu)
                continue;

            record_func(bus, slot, 0, id0);
            uint32_t hdr0 = pci_cfg_read32(bus, slot, 0, 0x0C);
            if ((hdr0 >> 16) & 0x80u) {
                for (uint8_t func = 1; func < 8; ++func) {
                    uint32_t idf = pci_cfg_read32(bus, slot, func, 0x00);
                    if ((idf & 0xFFFFu) != 0xFFFFu)
                        record_func(bus, slot, func, idf);
                }
            }
        }
    }

    serial_printf("[PCI ] Detected %d PCI function(s)\n", g_pci_count);
}

int pci_device_count(void)
{
    return g_pci_count;
}

const PciDevice *pci_get_device(int index)
{
    if (index < 0 || index >= g_pci_count)
        return 0;
    return &g_pci_devs[index];
}

const PciDevice *pci_find_class(uint8_t cls, uint8_t sub, int prog_if_or_neg1)
{
    for (int i = 0; i < g_pci_count; ++i) {
        if (g_pci_devs[i].class_code == cls && g_pci_devs[i].subclass == sub) {
            if (prog_if_or_neg1 < 0 || g_pci_devs[i].prog_if == (uint8_t)prog_if_or_neg1)
                return &g_pci_devs[i];
        }
    }
    return 0;
}

const PciDevice *pci_find_device(uint16_t vid, uint16_t did)
{
    for (int i = 0; i < g_pci_count; ++i) {
        if (g_pci_devs[i].vendor_id == vid && g_pci_devs[i].device_id == did)
            return &g_pci_devs[i];
    }
    return 0;
}

uint64_t pci_get_bar(const PciDevice *dev, int bar_idx, int *is_io_out)
{
    if (!dev || bar_idx < 0 || bar_idx > 5)
        return 0;

    uint8_t off = (uint8_t)(0x10 + bar_idx * 4);
    uint32_t lo = pci_cfg_read32(dev->bus, dev->slot, dev->func, off);
    if (lo & 1u) {
        if (is_io_out) *is_io_out = 1;
        return (uint64_t)(lo & ~0x3u);
    }

    if (is_io_out) *is_io_out = 0;
    uint32_t type = (lo >> 1) & 0x3u;
    uint64_t addr = (uint64_t)(lo & ~0xFu);
    if (type == 0x2u && bar_idx < 5) {
        uint32_t hi = pci_cfg_read32(dev->bus, dev->slot, dev->func, (uint8_t)(off + 4));
        addr |= ((uint64_t)hi << 32);
    }
    return addr;
}

void pci_enable_bus_master(const PciDevice *dev)
{
    if (!dev) return;
    uint16_t cmd = pci_cfg_read16(dev->bus, dev->slot, dev->func, 0x04);
    cmd |= 0x0007u; /* I/O space + Memory space + Bus Master */
    pci_cfg_write16(dev->bus, dev->slot, dev->func, 0x04, cmd);
}

void pci_disable_bus_master(const PciDevice *dev)
{
    if (!dev) return;
    uint16_t cmd = pci_cfg_read16(dev->bus, dev->slot, dev->func, 0x04);
    cmd &= (uint16_t)~0x0004u;
    pci_cfg_write16(dev->bus, dev->slot, dev->func, 0x04, cmd);
}

void pci_enable_memory_space(const PciDevice *dev)
{
    if (!dev) return;
    uint16_t cmd = pci_cfg_read16(dev->bus, dev->slot, dev->func, 0x04);
    cmd |= 0x0002u;
    pci_cfg_write16(dev->bus, dev->slot, dev->func, 0x04, cmd);
}

const char *pci_vendor_name(uint16_t vid)
{
    switch (vid) {
        case 0x8086: return "Intel";
        case 0x1022: return "AMD";
        case 0x10DE: return "NVIDIA";
        case 0x10EC: return "Realtek";
        case 0x1234: return "QEMU";
        case 0x1B36: return "RedHat";
        case 0x1AF4: return "VirtIO";
        case 0x15AD: return "VMware";
        default:     return "Vendor";
    }
}

const char *pci_class_name(uint8_t cls, uint8_t sub, uint8_t prog_if)
{
    switch (cls) {
        case 0x01:
            if (sub == 0x01) return "IDE Storage";
            if (sub == 0x06) return "SATA AHCI";
            if (sub == 0x08) return "NVMe SSD";
            return "Storage";
        case 0x02:
            if (sub == 0x00) return "Ethernet NIC";
            if (sub == 0x80) return "Wireless NIC";
            return "Network";
        case 0x03:
            return "VGA/GPU Display";
        case 0x04:
            if (sub == 0x01) return "AC97 Audio";
            if (sub == 0x03) return "HD Audio";
            return "Multimedia";
        case 0x05:
            return "Memory Ctrl";
        case 0x06:
            if (sub == 0x00) return "Host Bridge";
            if (sub == 0x01) return "ISA/LPC Bridge";
            if (sub == 0x04) return "PCI-PCI Bridge";
            return "Bridge";
        case 0x0C:
            if (sub == 0x03) {
                if (prog_if == 0x30) return "USB 3.0 xHCI";
                if (prog_if == 0x20) return "USB 2.0 EHCI";
                if (prog_if == 0x10) return "USB OHCI";
                if (prog_if == 0x00) return "USB UHCI";
                return "USB Ctrl";
            }
            if (sub == 0x05) return "SMBus Ctrl";
            return "Serial Bus";
        default:
            return "PCI Device";
    }
}
