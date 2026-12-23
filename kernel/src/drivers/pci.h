#pragma once

#include <stdint.h>

#define PCI_MAX_DEVICES 48

typedef struct {
    uint8_t  bus;
    uint8_t  slot;
    uint8_t  func;
    uint16_t vendor_id;
    uint16_t device_id;
    uint8_t  class_code;
    uint8_t  subclass;
    uint8_t  prog_if;
    uint8_t  header_type;
    uint8_t  irq_line;
} PciDevice;

void pci_scan(void);
int  pci_device_count(void);
const PciDevice *pci_get_device(int index);
const PciDevice *pci_find_class(uint8_t cls, uint8_t sub, int prog_if_or_neg1);
const PciDevice *pci_find_device(uint16_t vid, uint16_t did);

uint32_t pci_cfg_read32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset);
void     pci_cfg_write32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint32_t val);
uint16_t pci_cfg_read16(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset);
void     pci_cfg_write16(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint16_t val);

uint64_t pci_get_bar(const PciDevice *dev, int bar_idx, int *is_io_out);
void     pci_enable_bus_master(const PciDevice *dev);
void     pci_disable_bus_master(const PciDevice *dev);
void     pci_enable_memory_space(const PciDevice *dev);

const char *pci_vendor_name(uint16_t vid);
const char *pci_class_name(uint8_t cls, uint8_t sub, uint8_t prog_if);
