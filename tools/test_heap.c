#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define AIOS_SYNC_H
typedef struct { volatile uint32_t locked; } Spinlock;
static uint64_t spinlock_acquire(Spinlock *lock) { (void)lock; return 0; }
static void spinlock_release(Spinlock *lock, uint64_t flags) { (void)lock; (void)flags; }

#include "../kernel/src/mm/heap.c"

void serial_printf(const char *fmt, ...) { (void)fmt; }
void kernel_panic(const char *message) { fprintf(stderr, "%s\n", message); abort(); }
void *kmemset(void *dst, int value, size_t count) { return memset(dst, value, count); }
void *kmemcpy(void *dst, const void *src, size_t count) { return memcpy(dst, src, count); }
uint64_t pmm_alloc_page(void) { return 0; }
void pmm_free_page(uint64_t phys) { (void)phys; }
uint64_t vmm_get_kernel_pml4(void) { return 1; }
int vmm_map_page(uint64_t pml4, uint64_t va, uint64_t pa, uint64_t flags)
{ (void)pml4; (void)va; (void)pa; (void)flags; return 0; }
void vmm_unmap_page(uint64_t pml4, uint64_t va) { (void)pml4; (void)va; }
uint64_t vmm_virt_to_phys(uint64_t pml4, uint64_t va, uint64_t *flags)
{ (void)pml4; (void)va; (void)flags; return 0; }

int main(void)
{
    union {
        max_align_t alignment;
        unsigned char bytes[256];
    } storage;
    HeapBlock *block = (HeapBlock *)storage.bytes;
    memset(&storage, 0, sizeof(storage));
    block->magic = HEAP_MAGIC;
    block->is_free = 1;
    block->size = sizeof(storage.bytes) - sizeof(*block);
    g_head = g_tail = block;

    assert(kmalloc(SIZE_MAX) == NULL);
    assert(kmalloc(SIZE_MAX - 15u) == NULL);
    assert(block->is_free && block->size == sizeof(storage.bytes) - sizeof(*block));

    void *p = kmalloc(32);
    assert(p != NULL);
    assert(krealloc(p, SIZE_MAX) == NULL);
    assert(!block->is_free && block->size == 32);

    g_heap_end = UINT64_MAX - PAGE_SIZE;
    assert(heap_expand(PAGE_SIZE) == -1);
    puts("heap overflow tests passed");
    return 0;
}
