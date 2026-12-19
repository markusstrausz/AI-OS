#include "panic.h"
#include "../drivers/io.h"
#include "../drivers/serial.h"
#include "../drivers/fb.h"

void kernel_panic(const char *message)
{
    serial_printf("\n[KERNEL PANIC] %s\n", message ? message : "(unknown)");
    if (fb_ready()) {
        fb_set_color(0xFFFFFFFF, 0xFF8B0000);
        fb_printf("\n*** KERNEL PANIC: %s ***\n", message ? message : "(unknown)");
    }
    cpu_halt();
    __builtin_unreachable();
}

void kernel_panic_frame(const char *reason, const InterruptFrame *frame)
{
    if (fb_ready()) {
        fb_set_color(0xFFFFFFFF, 0xFF7A0000);
        fb_printf("\n*** CPU EXCEPTION: %s ***\n", reason ? reason : "Unknown");
        if (frame) {
            fb_printf("VEC=0x%llx ERR=0x%llx RIP=0x%016llx RSP=0x%016llx\n",
                      (unsigned long long)frame->int_no,
                      (unsigned long long)frame->err_code,
                      (unsigned long long)frame->rip,
                      (unsigned long long)frame->rsp);
        }
    }
    serial_puts("[KERNEL HALTED]\n");
    cpu_halt();
    __builtin_unreachable();
}
