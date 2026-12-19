#include "timer.h"
#include "io.h"
#include "../cpu/idt.h"
#include "../cpu/pic.h"

#define PIT_CH0_DATA 0x40
#define PIT_CMD      0x43
#define PIT_BASE_HZ  1193182ULL

static volatile uint64_t g_ticks = 0;
static uint32_t g_hz = 100;

static void timer_irq(const InterruptFrame *frame)
{
    (void)frame;
    ++g_ticks;
}

void timer_init(uint32_t hz)
{
    if (hz == 0)
        hz = 100;
    g_hz = hz;
    g_ticks = 0;

    uint32_t divisor = (uint32_t)(PIT_BASE_HZ / hz);
    if (divisor == 0)
        divisor = 1;

    outb(PIT_CMD, 0x36); /* Channel 0, lobyte/hibyte, rate generator */
    outb(PIT_CH0_DATA, (uint8_t)(divisor & 0xFF));
    outb(PIT_CH0_DATA, (uint8_t)((divisor >> 8) & 0xFF));

    irq_register(0, timer_irq);
    pic_unmask(0);
}

uint64_t timer_ticks(void)
{
    return g_ticks;
}

uint64_t timer_uptime_ms(void)
{
    return (g_ticks * 1000ULL) / (uint64_t)g_hz;
}

void timer_sleep_ms(uint64_t ms)
{
    uint64_t target = timer_uptime_ms() + ms;
    while (timer_uptime_ms() < target) {
        __asm__ volatile("hlt");
    }
}
