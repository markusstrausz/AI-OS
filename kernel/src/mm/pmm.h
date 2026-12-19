#ifndef AIOS_PMM_H
#define AIOS_PMM_H

#include <stddef.h>
#include <stdint.h>
#include <limine.h>

#define PAGE_SIZE 4096ULL

void pmm_init(const struct limine_memmap_response *memmap, uint64_t hhdm_offset);

uint64_t pmm_alloc_page(void);
uint64_t pmm_alloc_pages(size_t count);
void pmm_free_page(uint64_t phys_addr);
void pmm_free_pages(uint64_t phys_addr, size_t count);

uint64_t pmm_hhdm_offset(void);
uint64_t phys_to_virt(uint64_t phys_addr);
uint64_t virt_to_phys_hhdm(uint64_t virt_addr);

uint64_t pmm_total_pages(void);
uint64_t pmm_free_pages_count(void);
uint64_t pmm_used_pages_count(void);
uint64_t pmm_highest_address(void);

#endif
