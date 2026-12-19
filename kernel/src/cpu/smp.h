#pragma once

#define LIMINE_API_REVISION 3
#include <limine.h>
#include <stdint.h>

#define SMP_MAX_CPUS 16

typedef struct {
    uint32_t cpu_index;
    uint32_t lapic_id;
    int      is_bsp;
    volatile int online;
    volatile uint64_t heartbeats;
} CpuCoreInfo;

void smp_init(const struct limine_mp_response *mp);
uint32_t smp_cpu_count(void);
uint32_t smp_online_count(void);
int      smp_lapic_enabled(void);
uint64_t smp_lapic_base(void);
const CpuCoreInfo *smp_get_core(uint32_t idx);
void     smp_ap_timer_tick(void);
