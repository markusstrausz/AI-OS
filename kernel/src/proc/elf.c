#include "elf.h"
#include "../fs/vfs.h"
#include "../lib/kstring.h"
#include "../mm/pmm.h"
#include "../mm/vmm.h"
#include "../sched/sched.h"
#include "../drivers/serial.h"

#define ELF_MAGIC 0x464C457FU /* "\x7FELF" */
#define ET_EXEC   2
#define EM_X86_64 62
#define PT_LOAD   1
#define PF_X      0x1
#define PF_W      0x2

typedef struct __attribute__((packed)) {
    uint8_t  e_ident[16];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint64_t e_entry;
    uint64_t e_phoff;
    uint64_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    uint16_t e_shentsize;
    uint16_t e_shnum;
    uint16_t e_shstrndx;
} Elf64_Ehdr;

typedef struct __attribute__((packed)) {
    uint32_t p_type;
    uint32_t p_flags;
    uint64_t p_offset;
    uint64_t p_vaddr;
    uint64_t p_paddr;
    uint64_t p_filesz;
    uint64_t p_memsz;
    uint64_t p_align;
} Elf64_Phdr;

typedef struct { int pid; char path[96]; char arg[200]; } ExecInfo;
static ExecInfo g_exec_info[32];
static int g_exec_turn = 0;

int elf_exec_info(int pid, const char **path_out, const char **arg_out)
{
    for (int i = 0; i < 32; ++i)
        if (pid > 0 && g_exec_info[i].pid == pid) { *path_out = g_exec_info[i].path; *arg_out = g_exec_info[i].arg; return 0; }
    return -1;
}

int elf_exec_args(const char *vfs_path, const char *proc_name, int argc, const char **argv)
{
    const void *raw_data = 0;
    size_t raw_size = 0;
    if (vfs_read_file(vfs_path, &raw_data, &raw_size) != 0 || !raw_data || raw_size < sizeof(Elf64_Ehdr))
        return -1;

    const uint8_t *bytes = (const uint8_t *)raw_data;
    const Elf64_Ehdr *eh = (const Elf64_Ehdr *)bytes;

    if (*(const uint32_t *)eh->e_ident != ELF_MAGIC
        || eh->e_ident[4] != 2 /* ELFCLASS64 */
        || eh->e_type != ET_EXEC
        || eh->e_machine != EM_X86_64
        || eh->e_phentsize < sizeof(Elf64_Phdr)
        || eh->e_phnum == 0
        || eh->e_entry == 0
        || eh->e_entry >= 0x00007FFFFFF00000ULL) {
        serial_printf("[ELF ] Invalid ELF64 executable: %s\n", vfs_path);
        return -2;
    }

    uint64_t user_pml4 = vmm_create_user_pml4();
    if (!user_pml4)
        return -3;

    uint64_t mapped_bytes = 0;

    const uint64_t ustack_base = 0x00007FFFFFE00000ULL;
    const uint64_t ustack_end = ustack_base + 64ULL * PAGE_SIZE;
    for (uint16_t i = 0; i < eh->e_phnum; ++i) {
        uint64_t ph_span = (uint64_t)i * eh->e_phentsize;
        if (eh->e_phoff > raw_size || ph_span > raw_size - eh->e_phoff ||
            raw_size - (eh->e_phoff + ph_span) < sizeof(Elf64_Phdr)) {
            serial_printf("[ELF ] Truncated program header %u in %s\n", (unsigned)i, vfs_path);
            vmm_free_user_pml4(user_pml4);
            return -4;
        }
        uint64_t ph_off = eh->e_phoff + ph_span;
        const Elf64_Phdr *ph = (const Elf64_Phdr *)(bytes + ph_off);
        if (ph->p_type != PT_LOAD || ph->p_memsz == 0)
            continue;
        if (ph->p_filesz > ph->p_memsz ||
            ph->p_vaddr >= 0x00007FFFFFF00000ULL ||
            ph->p_memsz > 0x00007FFFFFF00000ULL - ph->p_vaddr ||
            ph->p_offset > raw_size ||
            ph->p_filesz > raw_size - ph->p_offset) {
            serial_printf("[ELF ] Invalid PT_LOAD segment %u in %s\n", (unsigned)i, vfs_path);
            vmm_free_user_pml4(user_pml4);
            return -4;
        }

        uint64_t seg_start = ph->p_vaddr & ~(PAGE_SIZE - 1);
        uint64_t seg_end   = (ph->p_vaddr + ph->p_memsz + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
        if (seg_start < ustack_end && seg_end > ustack_base) {
            serial_printf("[ELF ] PT_LOAD segment overlaps reserved user stack in %s\n", vfs_path);
            vmm_free_user_pml4(user_pml4);
            return -4;
        }
        uint64_t flags     = VMM_PRESENT | VMM_USER;
        if (ph->p_flags & PF_W) flags |= VMM_WRITE;
        if (!(ph->p_flags & PF_X)) flags |= VMM_NX;

        for (uint64_t va = seg_start; va < seg_end; va += PAGE_SIZE) {
            uint64_t existing_flags = 0;
            uint64_t existing_pa = vmm_virt_to_phys(user_pml4, va, &existing_flags);
            uint64_t pa = existing_pa;
            if (!pa) {
                pa = pmm_alloc_page();
                if (!pa || vmm_map_page(user_pml4, va, pa, flags) != 0) {
                    if (pa) pmm_free_page(pa);
                    vmm_free_user_pml4(user_pml4);
                    return -5;
                }
                mapped_bytes += PAGE_SIZE;
            } else {
                uint64_t merged = existing_flags | (flags & VMM_WRITE);
                if (!(flags & VMM_NX)) merged &= ~VMM_NX;
                if (merged != existing_flags)
                    (void)vmm_map_page(user_pml4, va, pa, merged);
            }
            /* Copy overlapping file bytes into physical page via HHDM */
            uint64_t page_end = va + PAGE_SIZE;
            uint64_t file_start = ph->p_vaddr;
            uint64_t file_end   = ph->p_vaddr + ph->p_filesz;
            uint64_t copy_s = (va > file_start) ? va : file_start;
            uint64_t copy_e = (page_end < file_end) ? page_end : file_end;
            if (copy_e > copy_s) {
                uint64_t src_off = ph->p_offset + (copy_s - ph->p_vaddr);
                size_t copy_len = (size_t)(copy_e - copy_s);
                if (src_off <= raw_size && copy_len <= raw_size - src_off) {
                    kmemcpy((uint8_t *)(uintptr_t)phys_to_virt(pa) + (copy_s - va),
                            bytes + src_off,
                            copy_len);
                }
            }
        }
    }

    /* Map 256 KiB user stack from 0x00007FFFFFE00000 */
    uint64_t stack_pages = 64;
    for (uint64_t p = 0; p < stack_pages; ++p) {
        uint64_t sp_pa = pmm_alloc_page();
        if (!sp_pa || vmm_map_page(user_pml4, ustack_base + p * PAGE_SIZE, sp_pa,
                                   VMM_PRESENT | VMM_USER | VMM_WRITE | VMM_NX) != 0) {
            if (sp_pa) pmm_free_page(sp_pa);
            vmm_free_user_pml4(user_pml4);
            return -6;
        }
    }
    uint64_t user_rsp = ustack_base + stack_pages * PAGE_SIZE;
    mapped_bytes += stack_pages * PAGE_SIZE;

    /* Push argc / argv strings onto user stack if provided */
    uint64_t argv_va = 0;
    if (argc > 0 && argv) {
        if (argc > 16) argc = 16;
        uint64_t ptrs[17];
        for (int i = argc - 1; i >= 0; --i) {
            const char *s = argv[i] ? argv[i] : "";
            size_t slen = kstrlen(s) + 1;
            if (slen > 2048) return (vmm_free_user_pml4(user_pml4), -8);
            user_rsp -= slen;
            copy_to_user(user_pml4, user_rsp, s, slen);
            ptrs[i] = user_rsp;
        }
        ptrs[argc] = 0;
        user_rsp &= ~0xFULL;
        size_t arr_sz = (size_t)(argc + 1) * sizeof(uint64_t);
        user_rsp -= arr_sz;
        copy_to_user(user_pml4, user_rsp, ptrs, arr_sz);
        argv_va = user_rsp;
        user_rsp &= ~0xFULL;
    }

    /* C _start expects System V call alignment: (RSP % 16) == 8 at entry */
    user_rsp = (user_rsp & ~0xFULL) - 8;

    int pid = sched_spawn_user_args(proc_name ? proc_name : "elfapp", eh->e_entry,
                                    user_rsp, user_pml4, (uint64_t)argc, argv_va);
    if (pid <= 0) {
        vmm_free_user_pml4(user_pml4);
        return -7;
    }
    sched_set_mem((uint32_t)pid, 16384ULL + mapped_bytes);
    ExecInfo *xi = &g_exec_info[g_exec_turn++ & 31];
    xi->pid = pid;
    kstrncpy(xi->path, vfs_path, sizeof(xi->path));
    kstrncpy(xi->arg, argc > 1 && argv && argv[1] ? argv[1] : "", sizeof(xi->arg));
    serial_printf("[ELF ] Launched '%s' (entry=0x%llx, pid=%d, mem=%llu KiB)\n",
                  vfs_path, (unsigned long long)eh->e_entry, pid,
                  (unsigned long long)((16384ULL + mapped_bytes) / 1024ULL));
    return pid;
}

int elf_exec(const char *vfs_path, const char *proc_name)
{
    return elf_exec_args(vfs_path, proc_name, 0, 0);
}
