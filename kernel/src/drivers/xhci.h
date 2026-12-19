#pragma once

#include <stdint.h>

int  xhci_init(void);
void xhci_poll(void);

int  xhci_is_ready(void);
int  xhci_hid_device_count(void);
int  xhci_has_keyboard(void);
int  xhci_has_mouse(void);
uint64_t xhci_event_count(void);

int         xhci_msc_is_ready(void);
const char *xhci_msc_model(void);
uint64_t    xhci_msc_sector_count(void);
int         xhci_msc_read_sectors(uint64_t lba, uint32_t count, void *buf);
int         xhci_msc_write_sectors(uint64_t lba, uint32_t count, const void *buf);
