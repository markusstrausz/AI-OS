#ifndef AIOS_FAT32_H
#define AIOS_FAT32_H

#include <stddef.h>
#include <stdint.h>

#define FAT32_MAX_NAME 128

typedef struct {
    char     name[FAT32_MAX_NAME];
    int      is_dir;
    uint32_t size;
    uint32_t first_cluster;
} Fat32DirItem;

int  fat32_mount(void);
int  fat32_is_mounted(void);
int  fat32_format_disk(const char *label);

int  fat32_stat(const char *rel_path, int *is_dir_out, size_t *size_out);
int  fat32_read_file(const char *rel_path, uint8_t **buf_out, size_t *size_out);
int  fat32_write_file(const char *rel_path, const void *data, size_t size);
int  fat32_mkdir(const char *rel_path);
int  fat32_delete(const char *rel_path);
int  fat32_list(const char *rel_dir, Fat32DirItem *out_items, int max_out);

void fat32_get_info(char *label_out, size_t label_cap,
                    uint64_t *total_kib_out, uint64_t *free_kib_out,
                    const char **part_kind_out, uint64_t *part_lba_out);

#endif
