#pragma once

#include <stddef.h>
#include <stdint.h>

int ahci_init(void);
int ahci_is_ready(void);
uint64_t ahci_sector_count(void);
const char *ahci_model(void);

int ahci_read_sectors(uint64_t lba, uint32_t count, void *buf);
int ahci_write_sectors(uint64_t lba, uint32_t count, const void *buf);

/* Persistent VFS Store (/home files saved to LBA 2048 on AHCI disk) */
int ahci_vfs_sync(void);
int ahci_vfs_load(void);
