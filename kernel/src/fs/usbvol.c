#include "fs/usbvol.h"

#include "drivers/xhci.h"
#include "fs/fat32.h"
#include "fs/vfs.h"
#include "lib/kstring.h"

typedef enum { ST_NONE = 0, ST_MOUNTED, ST_EJECTED, ST_UNUSABLE } StickState;

static StickState g_state[XHCI_MAX_MSC];
static const char *const g_paths[XHCI_MAX_MSC] = { "/usb", "/usb2", "/usb3" };

const char *usbvol_path(int i)  { return g_paths[i]; }
int usbvol_mounted(int i)       { return i >= 0 && i < XHCI_MAX_MSC && g_state[i] == ST_MOUNTED; }

int usbvol_from_path(const char *path)
{
    for (int i = 0; i < XHCI_MAX_MSC; ++i) {
        size_t n = kstrlen(g_paths[i]);
        if (g_state[i] == ST_MOUNTED && kstrncmp(path, g_paths[i], n) == 0 && (path[n] == '\0' || path[n] == '/'))
            return i;
    }
    return -1;
}

static void try_mount(int i, char *msg, size_t cap)
{
    const char *name = xhci_msc_name(i);
    if (xhci_msc_problem(i) || !xhci_msc_ready(i)) {
        g_state[i] = ST_UNUSABLE;
        ksnprintf(msg, cap, "USB-Stick '%s': %s", name, xhci_msc_problem(i) ? xhci_msc_problem(i) : "nicht bereit");
        return;
    }
    (void)vfs_mkdir(g_paths[i]); /* mount point, visible in "/" */
    if (fat32v_mount(i + 1) != 0) {
        const char *fs = fat32v_other_fs(i + 1);
        (void)vfs_delete(g_paths[i]);
        g_state[i] = ST_UNUSABLE;
        if (fs[0]) ksnprintf(msg, cap, "USB-Stick '%s' ist mit %s formatiert - lesbar ist nur FAT32", name, fs);
        else       ksnprintf(msg, cap, "USB-Stick '%s': kein FAT32-Dateisystem gefunden", name);
        return;
    }
    g_state[i] = ST_MOUNTED;
    char label[16];
    uint64_t kib = 0;
    fat32v_get_info(i + 1, label, sizeof(label), &kib, 0, 0, 0);
    ksnprintf(msg, cap, "USB-Stick '%s' (%llu MB) ist bereit unter %s", label[0] ? label : name,
              (unsigned long long)(kib / 1024u), g_paths[i]);
}

static int drop(int i)
{
    int rc = fat32v_unmount(i + 1);
    (void)vfs_delete(g_paths[i]);
    return rc;
}

int usbvol_poll(char *msg, size_t cap)
{
    if (xhci_take_hub_notice()) {
        ksnprintf(msg, cap, "USB-Hub erkannt: Geräte an einem Hub gehen nicht, bitte direkt anstecken");
        return 1;
    }
    for (int i = 0; i < XHCI_MAX_MSC; ++i) {
        int here = xhci_msc_present(i);
        if (here && g_state[i] == ST_NONE) {
            try_mount(i, msg, cap);
            return 1;
        }
        if (!here && g_state[i] != ST_NONE) {
            StickState was = g_state[i];
            g_state[i] = ST_NONE;
            if (was == ST_MOUNTED) {
                (void)drop(i);
                ksnprintf(msg, cap, "USB-Stick (%s) wurde ohne Auswerfen abgezogen", g_paths[i]);
            } else {
                ksnprintf(msg, cap, "USB-Stick entfernt");
            }
            return 1;
        }
        if (here && g_state[i] == ST_MOUNTED && !xhci_msc_ready(i)) {
            (void)drop(i);
            g_state[i] = ST_UNUSABLE;
            ksnprintf(msg, cap, "USB-Stick (%s) antwortet nicht mehr", g_paths[i]);
            return 1;
        }
    }
    return 0;
}

static void (*g_before_eject)(int i);
void usbvol_before_eject(void (*fn)(int i)) { g_before_eject = fn; }

int usbvol_eject(int i)
{
    if (!usbvol_mounted(i)) return -1;
    if (g_before_eject) g_before_eject(i); /* last chance to save */
    int rc = drop(i);
    if (xhci_msc_sync(i) != 0) rc = -1;
    g_state[i] = ST_EJECTED;
    return rc == 0 ? 0 : -2;
}

int usbvol_remount(int i)
{
    if (i < 0 || i >= XHCI_MAX_MSC || g_state[i] == ST_NONE || g_state[i] == ST_MOUNTED) return -1;
    g_state[i] = ST_NONE; /* the next poll mounts it */
    return 0;
}
