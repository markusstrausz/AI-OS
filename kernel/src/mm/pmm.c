#include "pmm.h"
#include "../drivers/serial.h"
#include "../lib/kstring.h"
#include "../lib/panic.h"
#include "../lib/sync.h"

static uint8_t *g_bitmap = 0;
static uint8_t *g_reserved_bitmap = 0;
static uint64_t g_bitmap_size = 0;
static uint64_t g_highest_addr = 0;
static uint64_t g_total_pages = 0;
static uint64_t g_used_pages = 0;
static uint64_t g_hhdm_offset = 0;
static uint64_t g_search_hint = 1;
static Spinlock g_pmm_lock = {0};

static inline uint64_t align_up(uint64_t val, uint64_t align)
{
    return (val + align - 1) & ~(align - 1);
}

static inline uint64_t align_down(uint64_t val, uint64_t align)
{
    return val & ~(align - 1);
}

static inline void bitmap_set(uint64_t page)
{
    g_bitmap[page / 8] |= (uint8_t)(1u << (page % 8));
}

static inline void bitmap_clear(uint64_t page)
{
    g_bitmap[page / 8] &= (uint8_t)~(1u << (page % 8));
}

static inline int bitmap_test(uint64_t page)
{
    return (g_bitmap[page / 8] & (uint8_t)(1u << (page % 8))) != 0;
}

static inline void reserved_set(uint64_t page)
{
    g_reserved_bitmap[page / 8] |= (uint8_t)(1u << (page % 8));
}

static inline void reserved_clear(uint64_t page)
{
    g_reserved_bitmap[page / 8] &= (uint8_t)~(1u << (page % 8));
}

static inline int reserved_test(uint64_t page)
{
    return (g_reserved_bitmap[page / 8] & (uint8_t)(1u << (page % 8))) != 0;
}

uint64_t pmm_hhdm_offset(void)
{
    return g_hhdm_offset;
}

uint64_t phys_to_virt(uint64_t phys_addr)
{
    return phys_addr + g_hhdm_offset;
}

uint64_t virt_to_phys_hhdm(uint64_t virt_addr)
{
    return virt_addr - g_hhdm_offset;
}

void pmm_init(const struct limine_memmap_response *memmap, uint64_t hhdm_offset)
{
    if (!memmap || memmap->entry_count == 0)
        kernel_panic("PMM: invalid memory map");

    g_hhdm_offset = hhdm_offset;
    g_highest_addr = 0;

    for (uint64_t i = 0; i < memmap->entry_count; ++i) {
        const struct limine_memmap_entry *e = memmap->entries[i];
        if (e->type == LIMINE_MEMMAP_USABLE) {
            if (e->length > UINT64_MAX - e->base)
                continue;
            uint64_t top = e->base + e->length;
            if (top > g_highest_addr)
                g_highest_addr = top;
        }
    }

    if (g_highest_addr == 0)
        kernel_panic("PMM: no usable physical RAM found");

    g_highest_addr = align_up(g_highest_addr, PAGE_SIZE);
    g_total_pages  = g_highest_addr / PAGE_SIZE;
    g_bitmap_size  = align_up((g_total_pages + 7) / 8, PAGE_SIZE);
    uint64_t bitmap_pair_size = g_bitmap_size * 2ULL;
    if (bitmap_pair_size < g_bitmap_size)
        kernel_panic("PMM: bitmap size overflow");

    uint64_t bitmap_phys = 0;
    for (uint64_t i = 0; i < memmap->entry_count; ++i) {
        const struct limine_memmap_entry *e = memmap->entries[i];
        if (e->type != LIMINE_MEMMAP_USABLE)
            continue;
        uint64_t base = align_up(e->base, PAGE_SIZE);
        uint64_t end  = align_down(e->base + e->length, PAGE_SIZE);
        if (end <= 0x100000ULL)
            continue;
        if (base < 0x100000ULL)
            base = 0x100000ULL;
        if (end > base && (end - base) >= bitmap_pair_size) {
            bitmap_phys = base;
            break;
        }
    }

    if (bitmap_phys == 0) {
        serial_printf("[PMM ] FAIL highest=0x%llx bitmap_size=%llu\n",
                      (unsigned long long)g_highest_addr,
                      (unsigned long long)g_bitmap_size);
        kernel_panic("PMM: failed to place physical frame bitmap");
    }

    g_bitmap = (uint8_t *)(uintptr_t)phys_to_virt(bitmap_phys);
    g_reserved_bitmap = g_bitmap + g_bitmap_size;
    kmemset(g_bitmap, 0xFF, (size_t)g_bitmap_size);
    kmemset(g_reserved_bitmap, 0xFF, (size_t)g_bitmap_size);
    g_used_pages = g_total_pages;

    for (uint64_t i = 0; i < memmap->entry_count; ++i) {
        const struct limine_memmap_entry *e = memmap->entries[i];
        if (e->type != LIMINE_MEMMAP_USABLE)
            continue;
        uint64_t start = align_up(e->base, PAGE_SIZE) / PAGE_SIZE;
        uint64_t end   = align_down(e->base + e->length, PAGE_SIZE) / PAGE_SIZE;
        for (uint64_t p = start; p < end && p < g_total_pages; ++p) {
            if (p == 0)
                continue; /* Never allocate physical page 0 */
            if (bitmap_test(p)) {
                bitmap_clear(p);
                --g_used_pages;
            }
            reserved_clear(p);
        }
    }

    /* Reserve bitmap's own physical pages */
    uint64_t bmp_start = bitmap_phys / PAGE_SIZE;
    uint64_t bmp_pages = bitmap_pair_size / PAGE_SIZE;
    for (uint64_t p = bmp_start; p < bmp_start + bmp_pages && p < g_total_pages; ++p) {
        if (!bitmap_test(p))
            ++g_used_pages;
        bitmap_set(p);
        reserved_set(p);
    }

    g_search_hint = 1;
}

uint64_t pmm_alloc_pages(size_t count)
{
    if (count == 0)
        return 0;

    uint64_t flags = spinlock_acquire(&g_pmm_lock);
    if (g_total_pages - g_used_pages < count) {
        spinlock_release(&g_pmm_lock, flags);
        serial_printf("[PMM ] OOM: requested %llu page(s), only %llu free\n",
                      (unsigned long long)count,
                      (unsigned long long)(g_total_pages - g_used_pages));
        return 0;
    }

    uint64_t run_start = 0;
    size_t run_len = 0;

    for (uint64_t pass = 0; pass < 2; ++pass) {
        uint64_t start = (pass == 0) ? g_search_hint : 1;
        uint64_t limit = (pass == 0) ? g_total_pages : g_search_hint;
        run_len = 0;

        for (uint64_t p = start; p < limit; ++p) {
            if (!bitmap_test(p)) {
                if (run_len == 0)
                    run_start = p;
                ++run_len;
                if (run_len == count) {
                    for (size_t k = 0; k < count; ++k) {
                        bitmap_set(run_start + k);
                    }
                    g_used_pages += count;
                    g_search_hint = run_start + count;
                    uint64_t phys = run_start * PAGE_SIZE;
                    spinlock_release(&g_pmm_lock, flags);
                    kmemset((void *)(uintptr_t)phys_to_virt(phys), 0, count * PAGE_SIZE);
                    return phys;
                }
            } else {
                run_len = 0;
            }
        }
    }
    spinlock_release(&g_pmm_lock, flags);
    serial_printf("[PMM ] Fragmented OOM: no contiguous run of %llu page(s)\n",
                  (unsigned long long)count);
    return 0;
}

uint64_t pmm_alloc_page(void)
{
    return pmm_alloc_pages(1);
}

void pmm_free_pages(uint64_t phys_addr, size_t count)
{
    if (phys_addr == 0 || (phys_addr & (PAGE_SIZE - 1)) != 0 || count == 0) {
        serial_printf("[PMM ] WARN invalid free addr=0x%llx count=%llu\n",
                      (unsigned long long)phys_addr, (unsigned long long)count);
        return;
    }
    uint64_t flags = spinlock_acquire(&g_pmm_lock);
    uint64_t start = phys_addr / PAGE_SIZE;
    for (size_t k = 0; k < count; ++k) {
        uint64_t p = start + k;
        if (p == 0 || p >= g_total_pages) {
            serial_printf("[PMM ] WARN out-of-range free page=%llu\n", (unsigned long long)p);
            break;
        }
        if (reserved_test(p)) {
            serial_printf("[PMM ] WARN refused to free reserved page phys=0x%llx\n",
                          (unsigned long long)(p * PAGE_SIZE));
            break;
        }
        if (bitmap_test(p)) {
            bitmap_clear(p);
            --g_used_pages;
        } else {
            serial_printf("[PMM ] WARN double-free page phys=0x%llx\n",
                          (unsigned long long)(p * PAGE_SIZE));
        }
    }
    if (start < g_search_hint)
        g_search_hint = start;
    spinlock_release(&g_pmm_lock, flags);
}

void pmm_free_page(uint64_t phys_addr)
{
    pmm_free_pages(phys_addr, 1);
}

uint64_t pmm_total_pages(void)      { return g_total_pages; }
uint64_t pmm_free_pages_count(void) { return g_total_pages - g_used_pages; }
uint64_t pmm_used_pages_count(void) { return g_used_pages; }
uint64_t pmm_highest_address(void)  { return g_highest_addr; }
