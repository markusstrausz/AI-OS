#include "drivers/wlan_ident.h"
#include "drivers/serial.h"
#include "lib/kstring.h"

static WlanDeviceInfo g_wlan_devices[WLAN_MAX_DEVICES];
static int g_wlan_count;

static void identify_device(WlanDeviceInfo *info)
{
    const PciDevice *pci = &info->pci;

    info->family = WLAN_FAMILY_UNKNOWN;
    info->chip_name = "Unknown 802.11 PCI device";
    info->driver_hint = "No in-tree driver";

    if (pci->vendor_id == 0x168C) {
        switch (pci->device_id) {
            case 0x001A:
                info->family = WLAN_FAMILY_ATHEROS_ATH5K;
                info->chip_name = "Atheros AR5xxx (ath5k)";
                info->driver_hint = "Open hardware reference available; legacy driver";
                break;
            case 0x002A:
            case 0x002B:
            case 0x002E:
            case 0x0030:
            case 0x0032:
            case 0x0034:
                info->family = WLAN_FAMILY_ATHEROS_ATH9K;
                if (pci->device_id == 0x002B) info->chip_name = "Atheros AR9285 (ath9k)";
                else if (pci->device_id == 0x002E) info->chip_name = "Atheros AR9287 (ath9k)";
                else if (pci->device_id == 0x0030) info->chip_name = "Atheros AR9380 (ath9k)";
                else if (pci->device_id == 0x0032) info->chip_name = "Atheros AR9485 (ath9k)";
                else if (pci->device_id == 0x0034) info->chip_name = "Atheros AR9462 (ath9k)";
                else info->chip_name = "Atheros 802.11n PCI device (ath9k)";
                info->driver_hint = "Reference target: ath9k (open Linux/FreeBSD sources)";
                break;
            default:
                info->chip_name = "Atheros PCI WLAN";
                info->driver_hint = "Vendor device ID requires firmware/chip verification";
                break;
        }
    } else if (pci->vendor_id == 0x10EC) {
        info->family = WLAN_FAMILY_REALTEK;
        info->chip_name = "Realtek PCI WLAN";
        info->driver_hint = "Chipset-specific driver/firmware required";
    } else if (pci->vendor_id == 0x8086) {
        info->family = WLAN_FAMILY_INTEL;
        info->chip_name = "Intel PCI WLAN";
        info->driver_hint = "Chipset-specific iwlwifi driver/firmware required";
    }
}

void wlan_ident_scan(void)
{
    g_wlan_count = 0;

    for (int i = 0; i < pci_device_count() && g_wlan_count < WLAN_MAX_DEVICES; ++i) {
        const PciDevice *pci = pci_get_device(i);
        if (!pci)
            continue;

        int is_wireless = pci->class_code == 0x02 && pci->subclass == 0x80;
        if (!is_wireless && pci->vendor_id == 0x168C)
            is_wireless = 1;

        if (!is_wireless)
            continue;

        WlanDeviceInfo *info = &g_wlan_devices[g_wlan_count++];
        kmemcpy(&info->pci, pci, sizeof(*pci));
        identify_device(info);
        serial_printf("[WLAN] %02x:%02x.%u %04x:%04x %s [%s]\n",
                      pci->bus, pci->slot, pci->func,
                      pci->vendor_id, pci->device_id,
                      info->chip_name, info->driver_hint);
    }

    if (g_wlan_count == 0)
        serial_puts("[WLAN] No PCI WLAN device identified\n");
}

int wlan_ident_count(void)
{
    return g_wlan_count;
}

const WlanDeviceInfo *wlan_ident_get(int index)
{
    if (index < 0 || index >= g_wlan_count)
        return 0;
    return &g_wlan_devices[index];
}

const char *wlan_family_name(WlanFamily family)
{
    switch (family) {
        case WLAN_FAMILY_ATHEROS_ATH5K: return "Atheros ath5k";
        case WLAN_FAMILY_ATHEROS_ATH9K: return "Atheros ath9k";
        case WLAN_FAMILY_REALTEK:       return "Realtek";
        case WLAN_FAMILY_INTEL:         return "Intel";
        case WLAN_FAMILY_UNKNOWN:       return "Unknown";
        default:                        return "None";
    }
}
