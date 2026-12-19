#ifndef AIOS_GDT_H
#define AIOS_GDT_H

#include <stdint.h>

#define GDT_KERNEL_CODE 0x08
#define GDT_KERNEL_DATA 0x10
#define GDT_USER_DATA   0x18
#define GDT_USER_CODE   0x20
#define GDT_TSS_SEL     0x28

void gdt_init(void);
void gdt_init_ap(uint32_t cpu_idx);
void tss_set_rsp0(uint64_t rsp0);

#endif
