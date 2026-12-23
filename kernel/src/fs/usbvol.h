#ifndef AIOS_USBVOL_H
#define AIOS_USBVOL_H

#include <stddef.h>

/* USB sticks as removable drives: /usb, /usb2, /usb3 */
int         usbvol_poll(char *msg, size_t cap); /* 1 = something changed, text in msg */
void usbvol_before_eject(void (*fn)(int i)); /* called while the stick can still be written */
int         usbvol_eject(int i);                /* 0 = may be unplugged, -1 = nothing there, -2 = write error */
int         usbvol_remount(int i);              /* mount again after ejecting */
const char *usbvol_path(int i);
int         usbvol_from_path(const char *path); /* mounted stick that path lies on, or -1 */
int         usbvol_mounted(int i);

#endif
