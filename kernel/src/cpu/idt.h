#ifndef AIOS_IDT_H
#define AIOS_IDT_H

#include <stdint.h>

typedef struct __attribute__((packed)) {
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8;
    uint64_t rbp, rdi, rsi, rdx, rcx, rbx, rax;
    uint64_t int_no;
    uint64_t err_code;
    uint64_t rip, cs, rflags, rsp, ss;
} InterruptFrame;

typedef void (*IrqHandler)(const InterruptFrame *frame);
typedef uint64_t (*SyscallHandler)(InterruptFrame *frame);

void idt_init(void);
void idt_load_ap(void);
void irq_register(uint8_t irq, IrqHandler handler);
void syscall_register_handler(SyscallHandler handler);

#endif
