#include "cpu/smp.h"
#include "cpu/fpu.h"
#include "cpu/gdt.h"
#include "cpu/idt.h"
#include "drivers/io.h"
#include "drivers/serial.h"
#include "lib/kstring.h"
#include "mm/vmm.h"

#define IA32_APIC_BASE_MSR 0x1Bu
#define LAPIC_REG_ID       0x020u
#define LAPIC_REG_EOI      0x0B0u
#define LAPIC_REG_SVR      0x0F0u
#define LAPIC_REG_LVT_TMR  0x320u
#define LAPIC_REG_TMR_ICR  0x380u
#define LAPIC_REG_TMR_CCR  0x390u
#define LAPIC_REG_TMR_DCR  0x3E0u

static CpuCoreInfo g_cores[SMP_MAX_CPUS];
static uint32_t g_total_cpus = 1;
static volatile uint32_t g_online_cpus = 1;
static volatile uint8_t *g_lapic_mmio = 0;
static uint64_t g_lapic_phys = 0;
static int g_lapic_ok = 0;
static uint32_t g_lapic_ticks_10ms = 1000000u;

static void rdmsr64(uint32_t msr, uint64_t *val_out)
{
    uint32_t lo = 0, hi = 0;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    *val_out = ((uint64_t)hi << 32) | lo;
}

static void wrmsr64(uint32_t msr, uint64_t val)
{
    uint32_t lo = (uint32_t)(val & 0xFFFFFFFFu);
    uint32_t hi = (uint32_t)(val >> 32);
    __asm__ volatile("wrmsr" : : "a"(lo), "d"(hi), "c"(msr));
}

static inline uint32_t lapic_read(uint32_t reg)
{
    return *(volatile uint32_t *)(g_lapic_mmio + reg);
}

static inline void lapic_write(uint32_t reg, uint32_t val)
{
    *(volatile uint32_t *)(g_lapic_mmio + reg) = val;
}

static void lapic_enable_core(void)
{
    uint64_t apic_msr = 0;
    rdmsr64(IA32_APIC_BASE_MSR, &apic_msr);
    if (!(apic_msr & (1ULL << 11))) {
        apic_msr |= (1ULL << 11); /* Global APIC enable */
        wrmsr64(IA32_APIC_BASE_MSR, apic_msr);
    }
    if (g_lapic_mmio) {
        uint32_t svr = lapic_read(LAPIC_REG_SVR);
        lapic_write(LAPIC_REG_SVR, svr | 0x1FFu); /* Software enable + spurious vec 0xFF */
    }
}

static void ap_entry(struct limine_mp_info *info)
{
    uint32_t idx = (uint32_t)info->extra_argument;

    vmm_enable_nx_on_ap();
    vmm_switch_pml4(vmm_get_kernel_pml4());
    gdt_init_ap(idx);
    idt_load_ap();
    fpu_init();
    lapic_enable_core();

    if (idx < SMP_MAX_CPUS) {
        g_cores[idx].lapic_id = g_lapic_mmio ? (lapic_read(LAPIC_REG_ID) >> 24) : info->lapic_id;
        g_cores[idx].online   = 1;
    }

    if (g_lapic_mmio) {
        lapic_write(LAPIC_REG_TMR_DCR, 0x03u);         /* Divide by 16 */
        lapic_write(LAPIC_REG_LVT_TMR, 0x20031u);      /* Periodic mode, vector 49 */
        lapic_write(LAPIC_REG_TMR_ICR, g_lapic_ticks_10ms); /* ~100 Hz calibrated */
    }

    __atomic_fetch_add(&g_online_cpus, 1, __ATOMIC_SEQ_CST);
    __asm__ volatile("sti");

    for (;;) {
        __asm__ volatile("hlt");
    }
}

void smp_ap_timer_tick(void)
{
    if (!g_lapic_mmio) return;
    uint32_t lid = lapic_read(LAPIC_REG_ID) >> 24;
    for (uint32_t i = 0; i < g_total_cpus; ++i) {
        if (!g_cores[i].is_bsp && g_cores[i].lapic_id == lid) {
            __atomic_fetch_add(&g_cores[i].heartbeats, 1, __ATOMIC_RELAXED);
            break;
        }
    }
    lapic_write(LAPIC_REG_EOI, 0);
}

void smp_init(const struct limine_mp_response *mp)
{
    kmemset(g_cores, 0, sizeof(g_cores));

    /* Map Local APIC on BSP */
    uint64_t apic_msr = 0;
    rdmsr64(IA32_APIC_BASE_MSR, &apic_msr);
    g_lapic_phys = apic_msr & 0xFFFFF000ULL;
    if (g_lapic_phys) {
        uint64_t virt = vmm_map_mmio(g_lapic_phys, 0x1000);
        if (virt) {
            g_lapic_mmio = (volatile uint8_t *)(uintptr_t)virt;
            lapic_enable_core();
            g_lapic_ok = 1;

            /* Calibrate LAPIC timer / 16 over 10ms using PIT channel 2 one-shot */
            uint8_t spk = inb(0x61);
            outb(0x61, (uint8_t)((spk & ~0x02u) | 0x01u));
            outb(0x43, 0xB0u); /* Ch2, lobyte/hibyte, mode 0 */
            outb(0x42, (uint8_t)(11932u & 0xFFu));
            outb(0x42, (uint8_t)(11932u >> 8));
            lapic_write(LAPIC_REG_TMR_DCR, 0x03u); /* /16 */
            lapic_write(LAPIC_REG_LVT_TMR, 0x10000u); /* masked */
            lapic_write(LAPIC_REG_TMR_ICR, 0xFFFFFFFFu);
            for (uint32_t w = 0; w < 2000000u && !(inb(0x61) & 0x20u); ++w)
                __asm__ volatile("pause");
            uint32_t rem = lapic_read(LAPIC_REG_TMR_CCR);
            uint32_t elapsed = 0xFFFFFFFFu - rem;
            lapic_write(LAPIC_REG_TMR_ICR, 0u);
            outb(0x61, spk);
            if (elapsed > 1000u && elapsed < 100000000u)
                g_lapic_ticks_10ms = elapsed;
        }
    }

    if (!mp || mp->cpu_count == 0) {
        g_total_cpus = 1;
        g_online_cpus = 1;
        g_cores[0].cpu_index = 0;
        g_cores[0].lapic_id  = g_lapic_mmio ? (lapic_read(LAPIC_REG_ID) >> 24) : 0;
        g_cores[0].is_bsp    = 1;
        g_cores[0].online    = 1;
        serial_printf("[SMP ] Single CPU mode (LAPIC=0x%llx)\n", (unsigned long long)g_lapic_phys);
        return;
    }

    uint64_t count = mp->cpu_count;
    if (count > SMP_MAX_CPUS) count = SMP_MAX_CPUS;
    g_total_cpus = (uint32_t)count;
    g_online_cpus = 1;

    uint32_t bsp_id = mp->bsp_lapic_id;
    for (uint32_t i = 0; i < g_total_cpus; ++i) {
        struct limine_mp_info *cpu = mp->cpus[i];
        g_cores[i].cpu_index = i;
        g_cores[i].lapic_id  = cpu->lapic_id;
        g_cores[i].is_bsp    = (cpu->lapic_id == bsp_id) ? 1 : 0;
        if (g_cores[i].is_bsp) {
            g_cores[i].online = 1;
        } else {
            cpu->extra_argument = (uint64_t)i;
            __atomic_store_n(&cpu->goto_address, ap_entry, __ATOMIC_SEQ_CST);
        }
    }

    /* Wait briefly (bounded) for all AP cores to come online */
    for (uint32_t spin = 0; spin < 5000000u && __atomic_load_n(&g_online_cpus, __ATOMIC_SEQ_CST) < g_total_cpus; ++spin) {
        __asm__ volatile("pause");
    }

    serial_printf("[SMP ] LAPIC=0x%llx (%s) | %u / %u CPU core(s) online\n",
                  (unsigned long long)g_lapic_phys,
                  g_lapic_ok ? "ON" : "OFF",
                  (unsigned)__atomic_load_n(&g_online_cpus, __ATOMIC_SEQ_CST),
                  (unsigned)g_total_cpus);
}

uint32_t smp_cpu_count(void)    { return g_total_cpus; }
uint32_t smp_online_count(void) { return __atomic_load_n(&g_online_cpus, __ATOMIC_SEQ_CST); }
int      smp_lapic_enabled(void){ return g_lapic_ok; }
uint64_t smp_lapic_base(void)   { return g_lapic_phys; }
const CpuCoreInfo *smp_get_core(uint32_t idx)
{
    return (idx < g_total_cpus) ? &g_cores[idx] : 0;
}
