#ifndef AIOS_SERIAL_H
#define AIOS_SERIAL_H

#include <stdarg.h>

void serial_init(void);
int  serial_start_input(void);
/* Returns a byte, -1 if empty, or -2 if input was lost. */
int  serial_try_getc(void);
void serial_putc(char ch);
void serial_puts(const char *str);
void serial_printf(const char *fmt, ...);
void serial_vprintf(const char *fmt, va_list args);

#endif
