#ifndef AIOS_KSTRING_H
#define AIOS_KSTRING_H

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

void *kmemset(void *dest, int value, size_t count);
void *kmemcpy(void *dest, const void *src, size_t count);
void *kmemmove(void *dest, const void *src, size_t count);
int kmemcmp(const void *a, const void *b, size_t count);
size_t kstrlen(const char *str);
int kstrcmp(const char *a, const char *b);
int kstrncmp(const char *a, const char *b, size_t n);
char *kstrncpy(char *dest, const char *src, size_t max_bytes);

/* Standard freestanding symbols Clang may emit automatically */
void *memset(void *dest, int value, size_t count);
void *memcpy(void *dest, const void *src, size_t count);
void *memmove(void *dest, const void *src, size_t count);
int memcmp(const void *a, const void *b, size_t count);

void ksnprintf(char *buf, size_t size, const char *fmt, ...);
void kvsnprintf(char *buf, size_t size, const char *fmt, va_list args);

#endif
