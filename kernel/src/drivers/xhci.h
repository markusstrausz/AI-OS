#pragma once

#include <stdint.h>

#define XHCI_MAX_MSC 3 /* USB sticks at the same time */

int  xhci_init(void);
void xhci_poll(void);

int  xhci_is_ready(void);
int  xhci_hid_device_count(void);
int  xhci_has_keyboard(void);
int  xhci_has_mouse(void);
uint64_t xhci_event_count(void);

int         xhci_msc_is_ready(void);
const char *xhci_msc_model(void);
/* Single sticks, 0 .. XHCI_MAX_MSC-1 */
int         xhci_msc_present(int i);  /* plugged in, usable or not */
int         xhci_msc_ready(int i);
const char *xhci_msc_problem(int i);  /* NULL = fine */
const char *xhci_msc_name(int i);
uint64_t    xhci_msc_sectors(int i);
int         xhci_msc_read(int i, uint64_t lba, uint32_t count, void *buf);
int         xhci_msc_write(int i, uint64_t lba, uint32_t count, const void *buf);
int         xhci_msc_sync(int i);
int         xhci_take_hub_notice(void);
