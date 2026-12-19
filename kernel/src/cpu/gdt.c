#include "gdt.h"
#include "../lib/kstring.h"

typedef struct __attribute__((packed)) {
    uint16_t limit_low;
    uint16_t base_low;
    uint8_t  base_mid;
    uint8_t  access;
    uint8_t  granularity;
    uint8_t  base_high;
} GdtEntry;

typedef struct __attribute__((packed)) {
    uint16_t limit_low;
    uint16_t base_low;
    uint8_t  base_mid;
    uint8_t  access;
    uint8_t  granularity;
    uint8_t  base_high;
    uint32_t base_upper;
    uint32_t reserved;
} TssDescriptor;

typedef struct __attribute__((packed)) {
    uint32_t reserved0;
    uint64_t rsp0;
    uint64_t rsp1;
    uint64_t rsp2;
    uint64_t reserved1;
    uint64_t ist1;
    uint64_t ist2;
    uint64_t ist3;
    uint64_t ist4;
    uint64_t ist5;
    uint64_t ist6;
    uint64_t ist7;
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iopb_offset;
} TssEntry;

typedef struct __attribute__((packed)) {
    uint16_t limit;
    uint64_t base;
} GdtPointer;

typedef struct __attribute__((packed)) {
    GdtEntry      null_desc;
    GdtEntry      kernel_code;
    GdtEntry      kernel_data;
    GdtEntry      user_data;
    GdtEntry      user_code;
    TssDescriptor tss;
} GdtTable;

static GdtTable gdt;
static TssEntry tss;
static GdtPointer gdt_ptr;

#define MAX_SMP_CPUS 16
static GdtTable gdt_ap[MAX_SMP_CPUS];
static TssEntry tss_ap[MAX_SMP_CPUS];
static GdtPointer gdt_ptr_ap[MAX_SMP_CPUS];

extern void gdt_flush(const GdtPointer *ptr, uint16_t code_sel, uint16_t data_sel);
extern void tss_flush(uint16_t tss_sel);

static void set_gdt_entry(GdtEntry *entry, uint8_t access, uint8_t gran)
{
    entry->limit_low   = 0xFFFF;
    entry->base_low    = 0;
    entry->base_mid    = 0;
    entry->access      = access;
    entry->granularity = gran;
    entry->base_high   = 0;
}

static void init_gdt_table(GdtTable *tbl, TssEntry *te, GdtPointer *ptr)
{
    kmemset(tbl, 0, sizeof(*tbl));
    kmemset(te, 0, sizeof(*te));

    /* 64-bit GDT segments: L=1 (0x20 in gran) for code, 0x00 for data */
    set_gdt_entry(&tbl->kernel_code, 0x9A, 0x20);
    set_gdt_entry(&tbl->kernel_data, 0x92, 0x00);
    set_gdt_entry(&tbl->user_data,   0xF2, 0x00);
    set_gdt_entry(&tbl->user_code,   0xFA, 0x20);

    uint64_t tss_base = (uint64_t)(uintptr_t)te;
    uint32_t tss_limit = (uint32_t)(sizeof(*te) - 1);
    te->iopb_offset = sizeof(*te);

    tbl->tss.limit_low   = (uint16_t)(tss_limit & 0xFFFF);
    tbl->tss.base_low    = (uint16_t)(tss_base & 0xFFFF);
    tbl->tss.base_mid    = (uint8_t)((tss_base >> 16) & 0xFF);
    tbl->tss.access      = 0x89; /* Present, 64-bit TSS (Available) */
    tbl->tss.granularity = (uint8_t)((tss_limit >> 16) & 0x0F);
    tbl->tss.base_high   = (uint8_t)((tss_base >> 24) & 0xFF);
    tbl->tss.base_upper  = (uint32_t)((tss_base >> 32) & 0xFFFFFFFF);
    tbl->tss.reserved    = 0;

    ptr->limit = (uint16_t)(sizeof(*tbl) - 1);
    ptr->base  = (uint64_t)(uintptr_t)tbl;

    gdt_flush(ptr, GDT_KERNEL_CODE, GDT_KERNEL_DATA);
    tss_flush(GDT_TSS_SEL);
}

void gdt_init(void)
{
    init_gdt_table(&gdt, &tss, &gdt_ptr);
}

void gdt_init_ap(uint32_t cpu_idx)
{
    if (cpu_idx >= MAX_SMP_CPUS)
        cpu_idx = MAX_SMP_CPUS - 1;
    init_gdt_table(&gdt_ap[cpu_idx], &tss_ap[cpu_idx], &gdt_ptr_ap[cpu_idx]);
}

void tss_set_rsp0(uint64_t rsp0)
{
    tss.rsp0 = rsp0;
}
