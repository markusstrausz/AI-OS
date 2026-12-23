#include "vmm.h"
#include "pmm.h"
#include "../drivers/serial.h"
#include "../lib/kstring.h"
#include "../lib/panic.h"

extern uint8_t __kernel_start[];
extern uint8_t __requests_start[];
extern uint8_t __requests_end[];
extern uint8_t __text_start[];
extern uint8_t __text_end[];
extern uint8_t __rodata_start[];
extern uint8_t __rodata_end[];
extern uint8_t __data_start[];
extern uint8_t __kernel_end[];

static uint64_t g_kernel_pml4 = 0;
static int g_nx_enabled = 0;

static inline uint64_t align_up(uint64_t val, uint64_t align)
{
    return (val + align - 1) & ~(align - 1);
}

static inline uint64_t align_down(uint64_t val, uint64_t align)
{
    return val & ~(align - 1);
}

static inline void invlpg(uint64_t addr)
{
    __asm__ volatile("invlpg (%0)" : : "r"(addr) : "memory");
}

static void enable_nx_if_supported(void)
{
    uint32_t eax, ebx, ecx, edx;
    __asm__ volatile("cpuid"
                     : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
                     : "a"(0x80000000u), "c"(0));
    if (eax < 0x80000001u)
        return;

    __asm__ volatile("cpuid"
                     : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
                     : "a"(0x80000001u), "c"(0));
    if ((edx & (1u << 20)) == 0)
        return;

    uint32_t lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0xC0000080u));
    lo |= (1u << 11); /* IA32_EFER.NXE */
    __asm__ volatile("wrmsr" : : "a"(lo), "d"(hi), "c"(0xC0000080u));
    g_nx_enabled = 1;
}

static uint64_t *get_or_alloc_table(uint64_t *parent, uint64_t index, uint64_t int_flags)
{
    uint64_t entry = parent[index];
    if (entry & VMM_PRESENT) {
        if (entry & VMM_HUGE) {
            serial_printf("[VMM ] ERROR: attempted to descend into huge page entry=0x%llx\n",
                          (unsigned long long)entry);
            return 0;
        }
        if ((int_flags & VMM_USER) && !(entry & VMM_USER))
            parent[index] = entry | VMM_USER;
        return (uint64_t *)(uintptr_t)phys_to_virt(entry & VMM_ADDR_MASK);
    }

    uint64_t next_phys = pmm_alloc_page();
    if (!next_phys)
        return 0;

    parent[index] = (next_phys & VMM_ADDR_MASK) | int_flags;
    return (uint64_t *)(uintptr_t)phys_to_virt(next_phys);
}

int vmm_map_page(uint64_t pml4_phys, uint64_t virt_addr, uint64_t phys_addr, uint64_t flags)
{
    if (!pml4_phys)
        return -1;
    if (!g_nx_enabled)
        flags &= ~VMM_NX;

    virt_addr &= ~(PAGE_SIZE - 1);
    phys_addr &= ~(PAGE_SIZE - 1);

    uint64_t i4 = (virt_addr >> 39) & 0x1FF;
    uint64_t i3 = (virt_addr >> 30) & 0x1FF;
    uint64_t i2 = (virt_addr >> 21) & 0x1FF;
    uint64_t i1 = (virt_addr >> 12) & 0x1FF;

    uint64_t int_flags = VMM_PRESENT | VMM_WRITE | (flags & VMM_USER);

    uint64_t *p4 = (uint64_t *)(uintptr_t)phys_to_virt(pml4_phys);
    uint64_t *p3 = get_or_alloc_table(p4, i4, int_flags);
    if (!p3) return -1;
    uint64_t *p2 = get_or_alloc_table(p3, i3, int_flags);
    if (!p2) return -1;
    uint64_t *p1 = get_or_alloc_table(p2, i2, int_flags);
    if (!p1) return -1;

    p1[i1] = (phys_addr & VMM_ADDR_MASK) | (flags | VMM_PRESENT);
    invlpg(virt_addr);
    return 0;
}

static int vmm_map_huge_2m(uint64_t pml4_phys, uint64_t virt_addr, uint64_t phys_addr, uint64_t flags)
{
    if (!pml4_phys)
        return -1;
    if (!g_nx_enabled)
        flags &= ~VMM_NX;

    uint64_t i4 = (virt_addr >> 39) & 0x1FF;
    uint64_t i3 = (virt_addr >> 30) & 0x1FF;
    uint64_t i2 = (virt_addr >> 21) & 0x1FF;

    uint64_t int_flags = VMM_PRESENT | VMM_WRITE | (flags & VMM_USER);
    uint64_t *p4 = (uint64_t *)(uintptr_t)phys_to_virt(pml4_phys);
    uint64_t *p3 = get_or_alloc_table(p4, i4, int_flags);
    if (!p3) return -1;
    uint64_t *p2 = get_or_alloc_table(p3, i3, int_flags);
    if (!p2) return -1;

    /* Do not clobber an existing 4 KiB page table */
    if ((p2[i2] & VMM_PRESENT) && !(p2[i2] & VMM_HUGE))
        return -2;

    p2[i2] = (phys_addr & 0x000FFFFFFFE00000ULL) | (flags | VMM_PRESENT | VMM_HUGE);
    return 0;
}

uint64_t vmm_map_mmio(uint64_t phys_addr, size_t size)
{
    if (!g_kernel_pml4 || phys_addr == 0)
        return 0;
    if (size == 0)
        size = PAGE_SIZE;

    uint64_t start = align_down(phys_addr, PAGE_SIZE);
    uint64_t end   = align_up(phys_addr + size, PAGE_SIZE);
    uint64_t hhdm  = pmm_hhdm_offset();
    uint64_t flags = VMM_PRESENT | VMM_WRITE | VMM_NOCACHE | VMM_WRITETHRU | VMM_NX;

    for (uint64_t pa = start; pa < end; pa += PAGE_SIZE) {
        if (vmm_map_page(g_kernel_pml4, pa + hhdm, pa, flags) != 0)
            return 0;
    }
    return phys_addr + hhdm;
}

void vmm_unmap_page(uint64_t pml4_phys, uint64_t virt_addr)
{
    if (!pml4_phys)
        return;
    virt_addr &= ~(PAGE_SIZE - 1);

    uint64_t i4 = (virt_addr >> 39) & 0x1FF;
    uint64_t i3 = (virt_addr >> 30) & 0x1FF;
    uint64_t i2 = (virt_addr >> 21) & 0x1FF;
    uint64_t i1 = (virt_addr >> 12) & 0x1FF;

    uint64_t *p4 = (uint64_t *)(uintptr_t)phys_to_virt(pml4_phys);
    if (!(p4[i4] & VMM_PRESENT)) return;
    uint64_t *p3 = (uint64_t *)(uintptr_t)phys_to_virt(p4[i4] & VMM_ADDR_MASK);
    if (!(p3[i3] & VMM_PRESENT) || (p3[i3] & VMM_HUGE)) return;
    uint64_t *p2 = (uint64_t *)(uintptr_t)phys_to_virt(p3[i3] & VMM_ADDR_MASK);
    if (!(p2[i2] & VMM_PRESENT) || (p2[i2] & VMM_HUGE)) return;
    uint64_t *p1 = (uint64_t *)(uintptr_t)phys_to_virt(p2[i2] & VMM_ADDR_MASK);

    p1[i1] = 0;
    invlpg(virt_addr);
}

uint64_t vmm_virt_to_phys(uint64_t pml4_phys, uint64_t virt_addr, uint64_t *flags_out)
{
    if (!pml4_phys)
        return 0;

    uint64_t i4 = (virt_addr >> 39) & 0x1FF;
    uint64_t i3 = (virt_addr >> 30) & 0x1FF;
    uint64_t i2 = (virt_addr >> 21) & 0x1FF;
    uint64_t i1 = (virt_addr >> 12) & 0x1FF;

    uint64_t *p4 = (uint64_t *)(uintptr_t)phys_to_virt(pml4_phys);
    if (!(p4[i4] & VMM_PRESENT)) return 0;
    uint64_t *p3 = (uint64_t *)(uintptr_t)phys_to_virt(p4[i4] & VMM_ADDR_MASK);
    if (!(p3[i3] & VMM_PRESENT)) return 0;
    if (p3[i3] & VMM_HUGE) {
        if (flags_out) *flags_out = p3[i3] & ~VMM_ADDR_MASK;
        return (p3[i3] & 0x000FFFFFC0000000ULL) | (virt_addr & 0x3FFFFFFFULL);
    }
    uint64_t *p2 = (uint64_t *)(uintptr_t)phys_to_virt(p3[i3] & VMM_ADDR_MASK);
    if (!(p2[i2] & VMM_PRESENT)) return 0;
    if (p2[i2] & VMM_HUGE) {
        if (flags_out) *flags_out = p2[i2] & ~VMM_ADDR_MASK;
        return (p2[i2] & 0x000FFFFFFFE00000ULL) | (virt_addr & 0x1FFFFFULL);
    }
    uint64_t *p1 = (uint64_t *)(uintptr_t)phys_to_virt(p2[i2] & VMM_ADDR_MASK);
    if (!(p1[i1] & VMM_PRESENT)) return 0;

    if (flags_out)
        *flags_out = p1[i1] & ~VMM_ADDR_MASK;
    return (p1[i1] & VMM_ADDR_MASK) | (virt_addr & (PAGE_SIZE - 1));
}

static void map_kernel_range(uint64_t pml4, uint64_t vstart, uint64_t vend,
                             uint64_t kphys, uint64_t kvirt, uint64_t flags)
{
    uint64_t a = align_down(vstart, PAGE_SIZE);
    uint64_t b = align_up(vend, PAGE_SIZE);
    for (uint64_t va = a; va < b; va += PAGE_SIZE) {
        uint64_t pa = kphys + (va - kvirt);
        if (vmm_map_page(pml4, va, pa, flags) != 0)
            kernel_panic("VMM: failed to map kernel section");
    }
}

void vmm_switch_pml4(uint64_t pml4_phys)
{
    __asm__ volatile("mov %0, %%cr3" : : "r"(pml4_phys) : "memory");
}

uint64_t vmm_get_kernel_pml4(void)
{
    return g_kernel_pml4;
}

uint64_t vmm_create_user_pml4(void)
{
    uint64_t pml4 = pmm_alloc_page();
    if (!pml4)
        return 0;

    uint64_t *dst = (uint64_t *)(uintptr_t)phys_to_virt(pml4);
    const uint64_t *src = (const uint64_t *)(uintptr_t)phys_to_virt(g_kernel_pml4);
    /* Share upper-half kernel mappings (indices 256..511), keep lower-half empty for Ring 3 */
    for (int i = 256; i < 512; ++i)
        dst[i] = src[i];
    return pml4;
}

void vmm_free_user_pml4(uint64_t pml4_phys)
{
    if (!pml4_phys || pml4_phys == g_kernel_pml4)
        return;

    uint64_t active_cr3 = 0;
    __asm__ volatile("mov %%cr3, %0" : "=r"(active_cr3));
    if ((active_cr3 & VMM_ADDR_MASK) == (pml4_phys & VMM_ADDR_MASK)) {
        serial_printf("[VMM ] WARN refusing to free active CR3=0x%llx\n",
                      (unsigned long long)pml4_phys);
        return;
    }

    uint64_t *p4 = (uint64_t *)(uintptr_t)phys_to_virt(pml4_phys);
    for (int i4 = 0; i4 < 256; ++i4) {
        if (!(p4[i4] & VMM_PRESENT))
            continue;
        uint64_t pdpt_phys = p4[i4] & VMM_ADDR_MASK;
        uint64_t *p3 = (uint64_t *)(uintptr_t)phys_to_virt(pdpt_phys);

        for (int i3 = 0; i3 < 512; ++i3) {
            if (!(p3[i3] & VMM_PRESENT) || (p3[i3] & VMM_HUGE))
                continue;
            uint64_t pd_phys = p3[i3] & VMM_ADDR_MASK;
            uint64_t *p2 = (uint64_t *)(uintptr_t)phys_to_virt(pd_phys);

            for (int i2 = 0; i2 < 512; ++i2) {
                if (!(p2[i2] & VMM_PRESENT) || (p2[i2] & VMM_HUGE))
                    continue;
                uint64_t pt_phys = p2[i2] & VMM_ADDR_MASK;
                uint64_t *p1 = (uint64_t *)(uintptr_t)phys_to_virt(pt_phys);

                for (int i1 = 0; i1 < 512; ++i1) {
                    if ((p1[i1] & VMM_PRESENT) && !(p1[i1] & VMM_SHARED)) {
                        uint64_t page_phys = p1[i1] & VMM_ADDR_MASK;
                        if (page_phys)
                            pmm_free_page(page_phys);
                    }
                }
                pmm_free_page(pt_phys);
            }
            pmm_free_page(pd_phys);
        }
        pmm_free_page(pdpt_phys);
    }
    pmm_free_page(pml4_phys);
}

int vmm_check_user_range(uint64_t pml4_phys, uint64_t user_va, size_t len, int require_write)
{
    if (!pml4_phys)
        return -1;
    if (len == 0)
        return (user_va < 0x0000800000000000ULL) ? 0 : -1;
    if (user_va == 0 || user_va >= 0x0000800000000000ULL)
        return -1;
    if (len > 0x0000800000000000ULL - user_va)
        return -1;

    uint64_t start = align_down(user_va, PAGE_SIZE);
    uint64_t end   = align_up(user_va + len, PAGE_SIZE);
    for (uint64_t va = start; va < end; va += PAGE_SIZE) {
        uint64_t flags = 0;
        if (!vmm_virt_to_phys(pml4_phys, va, &flags))
            return -1;
        if ((flags & (VMM_PRESENT | VMM_USER)) != (VMM_PRESENT | VMM_USER))
            return -1;
        if (require_write && !(flags & VMM_WRITE))
            return -1;
    }
    return 0;
}

int copy_from_user(uint64_t pml4_phys, void *dst, uint64_t user_va, size_t len)
{
    if (len == 0)
        return 0;
    if (!dst || vmm_check_user_range(pml4_phys, user_va, len, 0) != 0)
        return -1;

    uint8_t *out = (uint8_t *)dst;
    size_t done = 0;
    while (done < len) {
        uint64_t va = user_va + done;
        uint64_t pa = vmm_virt_to_phys(pml4_phys, va, 0);
        if (!pa)
            return -1;
        size_t page_rem = PAGE_SIZE - (size_t)(va & (PAGE_SIZE - 1));
        size_t chunk = (len - done < page_rem) ? (len - done) : page_rem;
        kmemcpy(out + done, (const void *)(uintptr_t)phys_to_virt(pa), chunk);
        done += chunk;
    }
    return 0;
}

int copy_to_user(uint64_t pml4_phys, uint64_t user_va, const void *src, size_t len)
{
    if (len == 0)
        return 0;
    if (!src || vmm_check_user_range(pml4_phys, user_va, len, 1) != 0)
        return -1;

    const uint8_t *in = (const uint8_t *)src;
    size_t done = 0;
    while (done < len) {
        uint64_t va = user_va + done;
        uint64_t pa = vmm_virt_to_phys(pml4_phys, va, 0);
        if (!pa)
            return -1;
        size_t page_rem = PAGE_SIZE - (size_t)(va & (PAGE_SIZE - 1));
        size_t chunk = (len - done < page_rem) ? (len - done) : page_rem;
        kmemcpy((void *)(uintptr_t)phys_to_virt(pa), in + done, chunk);
        done += chunk;
    }
    return 0;
}

int copy_user_str(uint64_t pml4_phys, char *dst, uint64_t user_va, size_t max_len)
{
    if (!dst || max_len == 0 || !pml4_phys || user_va == 0 || user_va >= 0x0000800000000000ULL)
        return -1;

    for (size_t i = 0; i < max_len; ++i) {
        uint64_t va = user_va + i;
        if (va >= 0x0000800000000000ULL)
            return -1;
        uint64_t flags = 0;
        uint64_t pa = vmm_virt_to_phys(pml4_phys, va, &flags);
        if (!pa || (flags & (VMM_PRESENT | VMM_USER)) != (VMM_PRESENT | VMM_USER))
            return -1;
        char ch = *(const char *)(uintptr_t)phys_to_virt(pa);
        dst[i] = ch;
        if (ch == '\0')
            return (int)i;
    }
    dst[max_len - 1] = '\0';
    return -1;
}

int vmm_nx_enabled(void)
{
    return g_nx_enabled;
}

void vmm_enable_nx_on_ap(void)
{
    if (!g_nx_enabled)
        return;
    uint32_t lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0xC0000080u));
    lo |= (1u << 11);
    __asm__ volatile("wrmsr" : : "a"(lo), "d"(hi), "c"(0xC0000080u));
}

void vmm_init(const struct limine_memmap_response *memmap,
              uint64_t hhdm_offset,
              uint64_t kernel_phys_base,
              uint64_t kernel_virt_base)
{
    enable_nx_if_supported();

    g_kernel_pml4 = pmm_alloc_page();
    if (!g_kernel_pml4)
        kernel_panic("VMM: out of memory allocating kernel PML4");

    /* 1. Map kernel ELF sections with strict W^X permissions */
    map_kernel_range(g_kernel_pml4, (uint64_t)(uintptr_t)__requests_start,
                     (uint64_t)(uintptr_t)__requests_end,
                     kernel_phys_base, kernel_virt_base, VMM_PRESENT | VMM_NX);
    map_kernel_range(g_kernel_pml4, (uint64_t)(uintptr_t)__text_start,
                     (uint64_t)(uintptr_t)__text_end,
                     kernel_phys_base, kernel_virt_base, VMM_PRESENT);
    map_kernel_range(g_kernel_pml4, (uint64_t)(uintptr_t)__rodata_start,
                     (uint64_t)(uintptr_t)__rodata_end,
                     kernel_phys_base, kernel_virt_base, VMM_PRESENT | VMM_NX);
    map_kernel_range(g_kernel_pml4, (uint64_t)(uintptr_t)__data_start,
                     (uint64_t)(uintptr_t)__kernel_end,
                     kernel_phys_base, kernel_virt_base, VMM_PRESENT | VMM_WRITE | VMM_NX);

    /* 2. Map Higher-Half Direct Map (HHDM) regions from Limine memmap */
    for (uint64_t i = 0; i < memmap->entry_count; ++i) {
        const struct limine_memmap_entry *e = memmap->entries[i];
        int should_map = (e->type == LIMINE_MEMMAP_USABLE)
                      || (e->type == LIMINE_MEMMAP_BOOTLOADER_RECLAIMABLE)
                      || (e->type == LIMINE_MEMMAP_EXECUTABLE_AND_MODULES)
                      || (e->type == LIMINE_MEMMAP_ACPI_RECLAIMABLE)
                      || (e->type == LIMINE_MEMMAP_ACPI_NVS)
                      || (e->type == LIMINE_MEMMAP_FRAMEBUFFER);
        if (!should_map)
            continue;

        uint64_t flags = VMM_PRESENT | VMM_WRITE | VMM_NX;
        if (e->type == LIMINE_MEMMAP_FRAMEBUFFER)
            flags |= VMM_WRITETHRU;

        uint64_t base = align_down(e->base, PAGE_SIZE);
        uint64_t end  = align_up(e->base + e->length, PAGE_SIZE);
        uint64_t pa   = base;
        while (pa < end) {
            uint64_t va = pa + hhdm_offset;
            if (e->type != LIMINE_MEMMAP_FRAMEBUFFER &&
                ((pa | va) & 0x1FFFFFULL) == 0 &&
                (end - pa) >= 0x200000ULL &&
                vmm_map_huge_2m(g_kernel_pml4, va, pa, flags) == 0) {
                pa += 0x200000ULL;
            } else {
                if (vmm_map_page(g_kernel_pml4, va, pa, flags) != 0)
                    kernel_panic("VMM: failed to map HHDM region");
                pa += PAGE_SIZE;
            }
        }
    }

    /* 3. Activate AI-OS kernel page tables */
    vmm_switch_pml4(g_kernel_pml4);
}
