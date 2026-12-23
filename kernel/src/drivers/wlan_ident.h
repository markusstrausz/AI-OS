#pragma once

#include "drivers/pci.h"

#define WLAN_MAX_DEVICES 8

typedef enum {
    WLAN_FAMILY_NONE = 0,
    WLAN_FAMILY_ATHEROS_ATH5K,
    WLAN_FAMILY_ATHEROS_ATH9K,
    WLAN_FAMILY_REALTEK,
    WLAN_FAMILY_INTEL,
    WLAN_FAMILY_UNKNOWN
} WlanFamily;

typedef struct {
    PciDevice pci;
    WlanFamily family;
    const char *chip_name;
    const char *driver_hint;
} WlanDeviceInfo;

void wlan_ident_scan(void);
int wlan_ident_count(void);
const WlanDeviceInfo *wlan_ident_get(int index);
const char *wlan_family_name(WlanFamily family);
