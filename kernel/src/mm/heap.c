#include "heap.h"
#include "pmm.h"
#include "vmm.h"
#include "../lib/kstring.h"
#include "../lib/panic.h"
#include "../lib/sync.h"

#define KERNEL_HEAP_START 0xffffa00000000000ULL
#define HEAP_MAGIC        0x48454150U /* "HEAP" */

typedef struct HeapBlock {
    uint32_t magic;
    uint32_t is_free;
    size_t   size;
    struct HeapBlock *prev;
    struct HeapBlock *next;
} HeapBlock;

_Static_assert(sizeof(HeapBlock) == 32, "HeapBlock must be 32 bytes (16-byte aligned)");

static uint64_t g_heap_end = KERNEL_HEAP_START;
static HeapBlock *g_head = 0;
static HeapBlock *g_tail = 0;
static uint64_t g_alloc_calls = 0;
static uint64_t g_free_calls = 0;
static Spinlock g_heap_lock = {0};

static inline size_t align16(size_t n)
{
    return (n + 15u) & ~(size_t)15u;
}

static int heap_expand(size_t min_bytes)
{
    size_t needed = align16(min_bytes) + sizeof(HeapBlock);
    size_t pages = (needed + PAGE_SIZE - 1) / PAGE_SIZE;
    if (pages < 4)
        pages = 4;

    uint64_t region_start = g_heap_end;
    uint64_t pml4 = vmm_get_kernel_pml4();

    for (size_t i = 0; i < pages; ++i) {
        uint64_t phys = pmm_alloc_page();
        if (!phys)
            return -1;
        if (vmm_map_page(pml4, g_heap_end, phys, VMM_PRESENT | VMM_WRITE | VMM_NX) != 0) {
            pmm_free_page(phys);
            return -1;
        }
        g_heap_end += PAGE_SIZE;
    }

    size_t added_bytes = pages * PAGE_SIZE;
    if (g_tail && g_tail->is_free) {
        g_tail->size += added_bytes;
        return 0;
    }

    HeapBlock *block = (HeapBlock *)(uintptr_t)region_start;
    block->magic   = HEAP_MAGIC;
    block->is_free = 1;
    block->size    = added_bytes - sizeof(HeapBlock);
    block->prev    = g_tail;
    block->next    = 0;

    if (g_tail)
        g_tail->next = block;
    else
        g_head = block;
    g_tail = block;
    return 0;
}

void heap_init(size_t initial_pages)
{
    if (initial_pages < 4)
        initial_pages = 4;

    g_heap_end = KERNEL_HEAP_START;
    g_head = 0;
    g_tail = 0;
    g_alloc_calls = 0;
    g_free_calls = 0;

    uint64_t pml4 = vmm_get_kernel_pml4();
    for (size_t i = 0; i < initial_pages; ++i) {
        uint64_t phys = pmm_alloc_page();
        if (!phys)
            kernel_panic("HEAP: failed to allocate initial pages");
        if (vmm_map_page(pml4, g_heap_end, phys, VMM_PRESENT | VMM_WRITE | VMM_NX) != 0)
            kernel_panic("HEAP: failed to map initial heap page");
        g_heap_end += PAGE_SIZE;
    }

    HeapBlock *first = (HeapBlock *)(uintptr_t)KERNEL_HEAP_START;
    first->magic   = HEAP_MAGIC;
    first->is_free = 1;
    first->size    = initial_pages * PAGE_SIZE - sizeof(HeapBlock);
    first->prev    = 0;
    first->next    = 0;
    g_head = first;
    g_tail = first;
}

void *kmalloc(size_t size)
{
    if (size == 0)
        return 0;

    uint64_t flags = spinlock_acquire(&g_heap_lock);
    size_t wanted = align16(size);

    for (int attempt = 0; attempt < 2; ++attempt) {
        HeapBlock *cur = g_head;
        while (cur) {
            if (cur->magic != HEAP_MAGIC) {
                spinlock_release(&g_heap_lock, flags);
                kernel_panic("HEAP: corrupted block header in kmalloc");
            }

            if (cur->is_free && cur->size >= wanted) {
                if (cur->size >= wanted + sizeof(HeapBlock) + 16) {
                    HeapBlock *split = (HeapBlock *)((uint8_t *)(cur + 1) + wanted);
                    split->magic   = HEAP_MAGIC;
                    split->is_free = 1;
                    split->size    = cur->size - wanted - sizeof(HeapBlock);
                    split->prev    = cur;
                    split->next    = cur->next;
                    if (cur->next)
                        cur->next->prev = split;
                    else
                        g_tail = split;
                    cur->next = split;
                    cur->size = wanted;
                }
                cur->is_free = 0;
                ++g_alloc_calls;
                spinlock_release(&g_heap_lock, flags);
                return (void *)(cur + 1);
            }
            cur = cur->next;
        }
        if (heap_expand(wanted) != 0) {
            spinlock_release(&g_heap_lock, flags);
            return 0;
        }
    }
    spinlock_release(&g_heap_lock, flags);
    return 0;
}

void *kcalloc(size_t count, size_t size)
{
    if (count == 0 || size == 0)
        return 0;
    if (count > ((size_t)-1) / size)
        return 0;
    size_t total = count * size;
    void *ptr = kmalloc(total);
    if (ptr)
        kmemset(ptr, 0, total);
    return ptr;
}

void *krealloc(void *ptr, size_t new_size)
{
    if (!ptr)
        return kmalloc(new_size);
    if (new_size == 0) {
        kfree(ptr);
        return 0;
    }

    HeapBlock *blk = ((HeapBlock *)ptr) - 1;
    if (blk->magic != HEAP_MAGIC)
        kernel_panic("HEAP: invalid pointer passed to krealloc");

    if (blk->size >= align16(new_size))
        return ptr;

    void *next = kmalloc(new_size);
    if (!next)
        return 0;
    kmemcpy(next, ptr, blk->size);
    kfree(ptr);
    return next;
}

void kfree(void *ptr)
{
    if (!ptr)
        return;

    uint64_t flags = spinlock_acquire(&g_heap_lock);
    HeapBlock *blk = ((HeapBlock *)ptr) - 1;
    if (blk->magic != HEAP_MAGIC) {
        spinlock_release(&g_heap_lock, flags);
        kernel_panic("HEAP: invalid or double-free pointer in kfree");
    }
    if (blk->is_free) {
        spinlock_release(&g_heap_lock, flags);
        kernel_panic("HEAP: double free detected");
    }

    blk->is_free = 1;
    ++g_free_calls;

    /* Coalesce with next block if contiguous & free */
    if (blk->next && blk->next->is_free
        && ((uint8_t *)(blk + 1) + blk->size == (uint8_t *)blk->next)) {
        HeapBlock *nxt = blk->next;
        blk->size += sizeof(HeapBlock) + nxt->size;
        blk->next = nxt->next;
        if (nxt->next)
            nxt->next->prev = blk;
        else
            g_tail = blk;
        nxt->magic = 0;
    }

    /* Coalesce with previous block if contiguous & free */
    if (blk->prev && blk->prev->is_free
        && ((uint8_t *)(blk->prev + 1) + blk->prev->size == (uint8_t *)blk)) {
        HeapBlock *prv = blk->prev;
        prv->size += sizeof(HeapBlock) + blk->size;
        prv->next = blk->next;
        if (blk->next)
            blk->next->prev = prv;
        else
            g_tail = prv;
        blk->magic = 0;
    }
    spinlock_release(&g_heap_lock, flags);
}

void heap_get_stats(HeapStats *stats_out)
{
    if (!stats_out)
        return;
    uint64_t flags = spinlock_acquire(&g_heap_lock);
    kmemset(stats_out, 0, sizeof(*stats_out));
    stats_out->alloc_calls = g_alloc_calls;
    stats_out->free_calls  = g_free_calls;

    HeapBlock *cur = g_head;
    while (cur) {
        stats_out->total_bytes += cur->size;
        if (cur->is_free)
            stats_out->free_bytes += cur->size;
        else
            stats_out->used_bytes += cur->size;
        ++stats_out->block_count;
        cur = cur->next;
    }
    spinlock_release(&g_heap_lock, flags);
}
