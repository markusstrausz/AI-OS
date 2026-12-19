#ifndef AIOS_ACPI_H
#define AIOS_ACPI_H

#include <stdint.h>

void        acpi_init(uint64_t rsdp_addr);
int         acpi_is_ready(void);
int         acpi_poweroff(void);
int         acpi_reset(void);
const char *acpi_oem_id(void);
uint16_t    acpi_pm1a_cnt(void);
uint8_t     acpi_slp_typa(void);

#endif
