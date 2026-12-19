#ifndef AIOS_HEAP_H
#define AIOS_HEAP_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint64_t total_bytes;
    uint64_t used_bytes;
    uint64_t free_bytes;
    uint64_t largest_free;
    uint64_t free_blocks;
    uint64_t block_count;
    uint64_t alloc_calls;
    uint64_t free_calls;
} HeapStats;

void  heap_init(size_t initial_pages);
void *kmalloc(size_t size);
void *kcalloc(size_t count, size_t size);
void *krealloc(void *ptr, size_t new_size);
void  kfree(void *ptr);
void  heap_get_stats(HeapStats *stats_out);

#endif
