#include "serial.h"
#include "io.h"
#include "../cpu/idt.h"
#include "../cpu/pic.h"
#include "../lib/kstring.h"
#include "../lib/sync.h"

#define COM1_PORT 0x3F8
#define SERIAL_RX_CAP 1024

static int serial_ready = 0;
static Spinlock g_serial_lock = {0};
static Spinlock g_rx_lock = {0};
static uint8_t g_rx_buf[SERIAL_RX_CAP];
static uint32_t g_rx_head, g_rx_tail;
static int g_rx_overflow;

void serial_init(void)
{
    outb(COM1_PORT + 1, 0x00); /* Disable interrupts */
    outb(COM1_PORT + 3, 0x80); /* Enable DLAB (set baud rate divisor) */
    outb(COM1_PORT + 0, 0x03); /* Divisor low = 3 (38400 baud) */
    outb(COM1_PORT + 1, 0x00); /* Divisor high = 0 */
    outb(COM1_PORT + 3, 0x03); /* 8 bits, no parity, 1 stop bit */
    outb(COM1_PORT + 2, 0xC7); /* Enable FIFO, clear, 14-byte threshold */
    outb(COM1_PORT + 4, 0x0B); /* IRQs enabled, RTS/DSR set */

    /* Loopback check */
    outb(COM1_PORT + 4, 0x1E);
    outb(COM1_PORT + 0, 0xAE);
    if (inb(COM1_PORT + 0) != 0xAE) {
        serial_ready = 0;
        return;
    }

    /* Normal operation mode */
    outb(COM1_PORT + 4, 0x0F);
    serial_ready = 1;
}

static int is_transmit_empty(void)
{
    return (inb(COM1_PORT + 5) & 0x20) != 0;
}

static void serial_rx_irq(const InterruptFrame *frame)
{
    (void)frame;
    uint64_t f = spinlock_acquire(&g_rx_lock);
    uint8_t status;
    while (((status = inb(COM1_PORT + 5)) & 0x01u) != 0) {
        uint8_t ch = inb(COM1_PORT);
        uint32_t next = (g_rx_head + 1u) % SERIAL_RX_CAP;
        if (next == g_rx_tail || (status & 0x02u))
            g_rx_overflow = 1;
        if (next != g_rx_tail) {
            g_rx_buf[g_rx_head] = ch;
            g_rx_head = next;
        }
    }
    if (status & 0x02u) g_rx_overflow = 1;
    spinlock_release(&g_rx_lock, f);
}

int serial_start_input(void)
{
    if (!serial_ready) return -1;
    irq_register(4, serial_rx_irq);
    serial_rx_irq(NULL);
    pic_unmask(4);
    outb(COM1_PORT + 1, 0x01);
    return 0;
}

int serial_try_getc(void)
{
    uint64_t f = spinlock_acquire(&g_rx_lock);
    int ch = -1;
    if (g_rx_overflow) {
        g_rx_overflow = 0;
        g_rx_tail = g_rx_head;
        ch = -2;
    } else if (g_rx_head != g_rx_tail) {
        ch = g_rx_buf[g_rx_tail];
        g_rx_tail = (g_rx_tail + 1u) % SERIAL_RX_CAP;
    }
    spinlock_release(&g_rx_lock, f);
    return ch;
}

void serial_putc(char ch)
{
    if (!serial_ready)
        return;
    if (ch == '\n')
        serial_putc('\r');
    while (!is_transmit_empty())
        ;
    outb(COM1_PORT, (uint8_t)ch);
}

void serial_puts(const char *str)
{
    if (!str)
        return;
    uint64_t f = spinlock_acquire(&g_serial_lock);
    while (*str)
        serial_putc(*str++);
    spinlock_release(&g_serial_lock, f);
}

void serial_vprintf(const char *fmt, va_list args)
{
    char buf[1024];
    kvsnprintf(buf, sizeof(buf), fmt, args);
    serial_puts(buf);
}

void serial_printf(const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    serial_vprintf(fmt, args);
    va_end(args);
}
