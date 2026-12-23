#include "cpu/power.h"

#include "cpu/acpi.h"
#include "drivers/io.h"
#include "drivers/serial.h"

static void (*g_before_off)(void) = 0;

void power_set_hook(void (*fn)(void)) { g_before_off = fn; }

static void before_off(void)
{
    void (*fn)(void) = g_before_off;
    g_before_off = 0; /* not again if something goes wrong in there */
    if (fn) fn();
}

void sys_reboot(void)
{
    before_off();
    serial_puts("[PWR ] Rebooting system...\n");
    __asm__ volatile("cli");

    /* 0. Try ACPI Reset Register first */
    (void)acpi_reset();

    /* 1. Try 8042 PS/2 keyboard controller CPU reset line */
    for (int i = 0; i < 10000; i++) {
        if ((inb(0x64) & 0x02) == 0)
            break;
    }
    outb(0x64, 0xFE);

    /* 2. Try PCI Reset Control Register (0xCF9) */
    outb(0xCF9, 0x02);
    outb(0xCF9, 0x06);

    /* 3. Triple-fault fallback via null IDT */
    struct {
        uint16_t limit;
        uint64_t base;
    } __attribute__((packed)) null_idtr = { 0, 0 };
    __asm__ volatile("lidt %0; int $3" : : "m"(null_idtr));

    for (;;) {
        __asm__ volatile("hlt");
    }
}

void sys_shutdown(void)
{
    before_off();
    serial_puts("[PWR ] Shutting down system...\n");
    __asm__ volatile("cli");

    /* 1. Try true ACPI S5 poweroff via FADT PM1a_CNT */
    (void)acpi_poweroff();

    /* 2. QEMU / Bochs / VirtualBox ACPI PM poweroff ports fallback */
    outw(0x604, 0x2000);
    outw(0xB004, 0x2000);
    outw(0x4004, 0x3400);

    for (;;) {
        __asm__ volatile("hlt");
    }
}
