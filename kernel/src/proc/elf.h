#ifndef AIOS_ELF_H
#define AIOS_ELF_H

#include <stdint.h>

int elf_exec(const char *vfs_path, const char *proc_name);
int elf_exec_args(const char *vfs_path, const char *proc_name, int argc, const char **argv);

#endif
