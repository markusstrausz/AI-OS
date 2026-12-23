#include <assert.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../kernel/src/proc/elf.c"

typedef struct {
    uint64_t va;
    uint64_t pa;
    uint64_t flags;
} Mapping;

static unsigned char image[512];
static Mapping maps[80];
static size_t map_count;
static int launches;
static int duplicate_maps;

int vfs_read_file(const char *path, const void **data, size_t *size)
{
    (void)path;
    *data = image;
    *size = sizeof(image);
    return 0;
}

uint64_t pmm_alloc_page(void)
{
    return (uint64_t)(uintptr_t)calloc(1, PAGE_SIZE);
}

void pmm_free_page(uint64_t pa) { free((void *)(uintptr_t)pa); }
uint64_t phys_to_virt(uint64_t pa) { return pa; }
uint64_t vmm_create_user_pml4(void) { map_count = 0; return 1; }

void vmm_free_user_pml4(uint64_t pml4)
{
    (void)pml4;
    for (size_t i = 0; i < map_count; ++i) pmm_free_page(maps[i].pa);
    map_count = 0;
}

uint64_t vmm_virt_to_phys(uint64_t pml4, uint64_t va, uint64_t *flags)
{
    (void)pml4;
    for (size_t i = 0; i < map_count; ++i) {
        if (maps[i].va == va) {
            if (flags) *flags = maps[i].flags;
            return maps[i].pa;
        }
    }
    return 0;
}

int vmm_map_page(uint64_t pml4, uint64_t va, uint64_t pa, uint64_t flags)
{
    (void)pml4;
    for (size_t i = 0; i < map_count; ++i) {
        if (maps[i].va == va) {
            ++duplicate_maps;
            pmm_free_page(maps[i].pa);
            maps[i].pa = pa;
            maps[i].flags = flags;
            return 0;
        }
    }
    assert(map_count < sizeof(maps) / sizeof(maps[0]));
    maps[map_count++] = (Mapping){ va, pa, flags };
    return 0;
}

int copy_to_user(uint64_t pml4, uint64_t va, const void *src, size_t len)
{
    (void)pml4; (void)va; (void)src; (void)len;
    return 0;
}

int sched_spawn_user_args(const char *name, uint64_t entry, uint64_t rsp,
                          uint64_t cr3, uint64_t argc, uint64_t argv)
{
    (void)name; (void)entry; (void)rsp; (void)cr3; (void)argc; (void)argv;
    ++launches;
    return 42;
}

void sched_set_mem(uint32_t pid, uint64_t bytes) { (void)pid; (void)bytes; }
void serial_printf(const char *fmt, ...) { (void)fmt; }
void *kmemcpy(void *dst, const void *src, size_t n) { return memcpy(dst, src, n); }
size_t kstrlen(const char *s) { return strlen(s); }
char *kstrncpy(char *dst, const char *src, size_t cap)
{
    if (cap) {
        size_t n = strlen(src);
        if (n >= cap) n = cap - 1;
        memcpy(dst, src, n);
        dst[n] = '\0';
    }
    return dst;
}

static void make_image(uint64_t va, uint64_t size)
{
    memset(image, 0, sizeof(image));
    Elf64_Ehdr *eh = (Elf64_Ehdr *)image;
    eh->e_ident[0] = 0x7f; eh->e_ident[1] = 'E'; eh->e_ident[2] = 'L'; eh->e_ident[3] = 'F';
    eh->e_ident[4] = 2;
    eh->e_type = ET_EXEC;
    eh->e_machine = EM_X86_64;
    eh->e_entry = va;
    eh->e_phoff = sizeof(*eh);
    eh->e_phentsize = sizeof(Elf64_Phdr);
    eh->e_phnum = 1;
    Elf64_Phdr *ph = (Elf64_Phdr *)(image + eh->e_phoff);
    ph->p_type = PT_LOAD;
    ph->p_flags = PF_X;
    ph->p_vaddr = va;
    ph->p_memsz = size;
}

int main(void)
{
    const uint64_t stack = 0x00007FFFFFE00000ULL;
    make_image(stack, PAGE_SIZE);
    assert(elf_exec("/collision", "test") < 0);
    assert(!launches && !duplicate_maps && !map_count);

    make_image(stack - PAGE_SIZE, 2 * PAGE_SIZE);
    assert(elf_exec("/partial-collision", "test") < 0);
    assert(!launches && !duplicate_maps && !map_count);

    make_image(stack - PAGE_SIZE, PAGE_SIZE);
    assert(elf_exec("/adjacent", "test") == 42);
    assert(launches == 1 && !duplicate_maps);
    vmm_free_user_pml4(1);
    puts("ELF loader stack collision tests passed");
    return 0;
}
