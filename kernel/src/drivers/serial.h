#ifndef AIOS_SERIAL_H
#define AIOS_SERIAL_H

#include <stdarg.h>

void serial_init(void);
void serial_putc(char ch);
void serial_puts(const char *str);
void serial_printf(const char *fmt, ...);
void serial_vprintf(const char *fmt, va_list args);

#endif
