#ifndef AIOS_VMM_H
#define AIOS_VMM_H

#include <stddef.h>
#include <stdint.h>
#include <limine.h>

#define VMM_PRESENT  (1ULL << 0)
#define VMM_WRITE    (1ULL << 1)
#define VMM_USER     (1ULL << 2)
#define VMM_WRITETHRU (1ULL << 3)
#define VMM_NOCACHE  (1ULL << 4)
#define VMM_HUGE     (1ULL << 7)
#define VMM_SHARED   (1ULL << 9)
#define VMM_NX       (1ULL << 63)

#define VMM_ADDR_MASK 0x000FFFFFFFFFF000ULL

void vmm_init(const struct limine_memmap_response *memmap,
              uint64_t hhdm_offset,
              uint64_t kernel_phys_base,
              uint64_t kernel_virt_base);

int  vmm_map_page(uint64_t pml4_phys, uint64_t virt_addr, uint64_t phys_addr, uint64_t flags);
uint64_t vmm_map_mmio(uint64_t phys_addr, size_t size);
void vmm_unmap_page(uint64_t pml4_phys, uint64_t virt_addr);
uint64_t vmm_virt_to_phys(uint64_t pml4_phys, uint64_t virt_addr, uint64_t *flags_out);

uint64_t vmm_get_kernel_pml4(void);
uint64_t vmm_create_user_pml4(void);
void     vmm_free_user_pml4(uint64_t pml4_phys);
void     vmm_switch_pml4(uint64_t pml4_phys);
int      vmm_nx_enabled(void);
void     vmm_enable_nx_on_ap(void);

int vmm_check_user_range(uint64_t pml4_phys, uint64_t user_va, size_t len, int require_write);
int copy_from_user(uint64_t pml4_phys, void *dst, uint64_t user_va, size_t len);
int copy_to_user(uint64_t pml4_phys, uint64_t user_va, const void *src, size_t len);
int copy_user_str(uint64_t pml4_phys, char *dst, uint64_t user_va, size_t max_len);

#endif
