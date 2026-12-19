#ifndef AIOS_NVME_H
#define AIOS_NVME_H

#include <stdint.h>

int         nvme_init(void);
int         nvme_is_ready(void);
const char *nvme_model(void);
uint64_t    nvme_sector_count(void);
int         nvme_read_sectors(uint64_t lba, uint32_t count, void *buf);
int         nvme_write_sectors(uint64_t lba, uint32_t count, const void *buf);

#endif
