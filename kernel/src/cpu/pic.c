#include "pic.h"
#include "../drivers/io.h"

#define PIC1_CMD  0x20
#define PIC1_DATA 0x21
#define PIC2_CMD  0xA0
#define PIC2_DATA 0xA1
#define PIC_EOI   0x20

void pic_init(void)
{
    /* Start ICW1 initialization */
    outb(PIC1_CMD, 0x11); io_wait();
    outb(PIC2_CMD, 0x11); io_wait();

    /* ICW2: vector offsets (master -> 32..39, slave -> 40..47) */
    outb(PIC1_DATA, PIC_IRQ_BASE);     io_wait();
    outb(PIC2_DATA, PIC_IRQ_BASE + 8); io_wait();

    /* ICW3: master/slave cascade wiring */
    outb(PIC1_DATA, 0x04); io_wait();
    outb(PIC2_DATA, 0x02); io_wait();

    /* ICW4: 8086 mode */
    outb(PIC1_DATA, 0x01); io_wait();
    outb(PIC2_DATA, 0x01); io_wait();

    /* Mask all IRQs initially */
    outb(PIC1_DATA, 0xFF);
    outb(PIC2_DATA, 0xFF);
}

void pic_mask(uint8_t irq)
{
    uint16_t port = (irq < 8) ? PIC1_DATA : PIC2_DATA;
    uint8_t line  = (uint8_t)(irq & 7);
    uint8_t val   = (uint8_t)(inb(port) | (1u << line));
    outb(port, val);
}

void pic_unmask(uint8_t irq)
{
    if (irq >= 8) {
        /* Ensure cascade line IRQ2 on master PIC is unmasked */
        uint8_t m = (uint8_t)(inb(PIC1_DATA) & ~(1u << 2));
        outb(PIC1_DATA, m);
    }
    uint16_t port = (irq < 8) ? PIC1_DATA : PIC2_DATA;
    uint8_t line  = (uint8_t)(irq & 7);
    uint8_t val   = (uint8_t)(inb(port) & ~(1u << line));
    outb(port, val);
}

void pic_send_eoi(uint8_t irq)
{
    if (irq >= 8)
        outb(PIC2_CMD, PIC_EOI);
    outb(PIC1_CMD, PIC_EOI);
}
