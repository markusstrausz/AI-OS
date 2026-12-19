#pragma once

#include <stddef.h>
#include <stdint.h>

int  tar_load_ramdisk(const void *archive, size_t size, const char *mount_prefix, int *files_loaded);
uint64_t tar_ramdisk_bytes(void);
int      tar_ramdisk_files(void);
