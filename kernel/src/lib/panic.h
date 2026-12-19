#ifndef AIOS_PANIC_H
#define AIOS_PANIC_H

#include "../cpu/idt.h"

void kernel_panic(const char *message) __attribute__((noreturn));
void kernel_panic_frame(const char *reason, const InterruptFrame *frame) __attribute__((noreturn));

#endif
