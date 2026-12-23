#ifndef AIOS_DISKGUARD_H
#define AIOS_DISKGUARD_H

#include <stdint.h>

/* Built-in disks (SATA, NVMe) may only be written inside one open range of sectors.
 * It is closed at start. fat32.c opens it for disks that MariniOS formatted itself,
 * or when the user allows it. The drivers ask here before every write. */
void diskguard_open(uint64_t lba, uint64_t count);
void diskguard_close(void);
int  diskguard_is_open(void);
int  diskguard_allows(uint64_t lba, uint32_t count);
void diskguard_note_refused(void);
int  diskguard_take_refused(void); /* 1 if a write was refused since the last call */

#endif
