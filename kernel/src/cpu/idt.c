#include "idt.h"
#include "gdt.h"
#include "pic.h"
#include "smp.h"
#include "../dev/crash.h"
#include "../lib/panic.h"
#include "../drivers/serial.h"
#include "../sched/sched.h"

typedef struct __attribute__((packed)) {
    uint16_t offset_low;
    uint16_t selector;
    uint8_t  ist;
    uint8_t  type_attr;
    uint16_t offset_mid;
    uint32_t offset_high;
    uint32_t zero;
} IdtEntry;

typedef struct __attribute__((packed)) {
    uint16_t limit;
    uint64_t base;
} IdtPointer;

static IdtEntry idt[256];
static IdtPointer idt_ptr;
static IrqHandler irq_handlers[16];
static SyscallHandler g_syscall_handler = 0;

extern uint64_t isr_stub_table[50];
extern void isr_stub_128(void);
extern void isr_stub_255(void);

static const char *exception_names[32] = {
    "Division Error (#DE)",
    "Debug (#DB)",
    "Non-Maskable Interrupt",
    "Breakpoint (#BP)",
    "Overflow (#OF)",
    "Bound Range Exceeded (#BR)",
    "Invalid Opcode (#UD)",
    "Device Not Available (#NM)",
    "Double Fault (#DF)",
    "Coprocessor Segment Overrun",
    "Invalid TSS (#TS)",
    "Segment Not Present (#NP)",
    "Stack-Segment Fault (#SS)",
    "General Protection Fault (#GP)",
    "Page Fault (#PF)",
    "Reserved",
    "x87 Floating-Point Exception (#MF)",
    "Alignment Check (#AC)",
    "Machine Check (#MC)",
    "SIMD Floating-Point Exception (#XM)",
    "Virtualization Exception (#VE)",
    "Control Protection Exception (#CP)",
    "Reserved", "Reserved", "Reserved", "Reserved",
    "Reserved", "Reserved",
    "Hypervisor Injection Exception (#HV)",
    "VMM Communication Exception (#VC)",
    "Security Exception (#SX)",
    "Reserved"
};

static void idt_set_gate(uint8_t vector, uint64_t handler, uint8_t type_attr)
{
    idt[vector].offset_low  = (uint16_t)(handler & 0xFFFF);
    idt[vector].selector    = GDT_KERNEL_CODE;
    idt[vector].ist         = 0;
    idt[vector].type_attr   = type_attr;
    idt[vector].offset_mid  = (uint16_t)((handler >> 16) & 0xFFFF);
    idt[vector].offset_high = (uint32_t)((handler >> 32) & 0xFFFFFFFF);
    idt[vector].zero        = 0;
}

void irq_register(uint8_t irq, IrqHandler handler)
{
    if (irq < 16)
        irq_handlers[irq] = handler;
}

void syscall_register_handler(SyscallHandler handler)
{
    g_syscall_handler = handler;
}

uint64_t isr_handler(InterruptFrame *frame)
{
    if (frame->int_no == 255)
        return (uint64_t)(uintptr_t)frame;

    if (frame->int_no == 128) {
        if (g_syscall_handler)
            return g_syscall_handler(frame);
        return (uint64_t)(uintptr_t)frame;
    }

    if (frame->int_no == 48) {
        return sched_schedule(frame);
    }

    if (frame->int_no == 49) {
        smp_ap_timer_tick();
        return (uint64_t)(uintptr_t)frame;
    }

    if (frame->int_no >= PIC_IRQ_BASE && frame->int_no < PIC_IRQ_BASE + 16) {
        uint8_t irq = (uint8_t)(frame->int_no - PIC_IRQ_BASE);
        if (irq_handlers[irq])
            irq_handlers[irq](frame);
        pic_send_eoi(irq);
        if (irq == 0)
            return sched_schedule(frame);
        return (uint64_t)(uintptr_t)frame;
    }

    const char *name = (frame->int_no < 32) ? exception_names[frame->int_no] : "Unknown";
    uint64_t cr2 = 0;
    if (frame->int_no == 14) {
        __asm__ volatile("mov %%cr2, %0" : "=r"(cr2));
    }

    /* Isolate & recover from Ring-3 userland exceptions without crashing the kernel! */
    if ((frame->cs & 3u) == 3u && frame->int_no < 32) {
        crash_record_user_fault(frame, name, cr2);
        return sched_abort_current_from_irq(frame);
    }

    serial_printf("\n[EXCEPTION] Vector %u: %s (err=0x%llx)\n",
                  (unsigned)frame->int_no, name, (unsigned long long)frame->err_code);
    serial_printf("  RIP=0x%016llx CS=0x%llx RFLAGS=0x%llx\n",
                  (unsigned long long)frame->rip,
                  (unsigned long long)frame->cs,
                  (unsigned long long)frame->rflags);
    serial_printf("  RSP=0x%016llx RBP=0x%016llx RAX=0x%016llx RBX=0x%016llx\n",
                  (unsigned long long)frame->rsp,
                  (unsigned long long)frame->rbp,
                  (unsigned long long)frame->rax,
                  (unsigned long long)frame->rbx);
    if (frame->int_no == 14) {
        serial_printf("  CR2 (Fault Address)=0x%016llx\n", (unsigned long long)cr2);
    }
    kernel_panic_frame(name, frame);
}

void idt_init(void)
{
    for (int i = 0; i < 256; ++i) {
        idt[i].offset_low  = 0;
        idt[i].selector    = 0;
        idt[i].ist         = 0;
        idt[i].type_attr   = 0;
        idt[i].offset_mid  = 0;
        idt[i].offset_high = 0;
        idt[i].zero        = 0;
    }
    for (int i = 0; i < 16; ++i)
        irq_handlers[i] = 0;

    for (uint8_t i = 0; i < 50; ++i) {
        idt_set_gate(i, isr_stub_table[i], 0x8E);
    }
    /* Vector 0x80 (128): User-callable syscall gate (DPL=3 -> 0xEE) */
    idt_set_gate(128, (uint64_t)(uintptr_t)isr_stub_128, 0xEE);
    idt_set_gate(255, (uint64_t)(uintptr_t)isr_stub_255, 0x8E);

    idt_ptr.limit = (uint16_t)(sizeof(idt) - 1);
    idt_ptr.base  = (uint64_t)(uintptr_t)&idt;

    __asm__ volatile("lidt %0" : : "m"(idt_ptr));
}

void idt_load_ap(void)
{
    __asm__ volatile("lidt %0" : : "m"(idt_ptr));
}
