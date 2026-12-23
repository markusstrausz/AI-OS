#include "../kernel/src/drivers/ps2.c"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

void serial_puts(const char *str) { (void)str; abort(); }
void irq_register(uint8_t irq, IrqHandler handler) { (void)irq; (void)handler; abort(); }
void pic_unmask(uint8_t irq) { (void)irq; abort(); }
uint64_t timer_uptime_ms(void) { abort(); }

int main(void)
{
    assert(scancode_de_normal[0x56] == '<');
    assert(scancode_de_shift[0x56] == '>');
    assert(scancode_de_normal[0x55] == 0);
    assert(scancode_de_shift[0x55] == 0);
    assert(scancode_normal[0x33] == ',');
    assert(scancode_shift[0x33] == '<');
    assert(scancode_shift[0x34] == '>');
    puts("PS/2 keymap tests passed");
    return 0;
}
