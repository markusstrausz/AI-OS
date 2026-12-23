#ifndef AIOS_FAT32_H
#define AIOS_FAT32_H

#include <stddef.h>
#include <stdint.h>

#define FAT32_MAX_NAME 256
#define FAT32_VOLS     5   /* 0 = built-in disk, 1..3 = USB sticks, 4 = always empty */
#define FAT32_NONE     4   /* /disk while there is no drive for it */

typedef struct {
    char     name[FAT32_MAX_NAME];
    int      is_dir;
    uint32_t size;
    uint32_t first_cluster;
} Fat32DirItem;

/* fat32v_*: a given volume. fat32_*: the volume behind /disk. */
int  fat32v_mount(int vol);
int  fat32v_unmount(int vol);
int  fat32v_is_mounted(int vol);
const char *fat32v_other_fs(int vol);
uint64_t fat32v_free_kib(int vol);
int  fat32v_stat(int vol, const char *rel_path, int *is_dir_out, size_t *size_out);
int  fat32v_read_file(int vol, const char *rel_path, uint8_t **buf_out, size_t *size_out);
int  fat32v_write_file(int vol, const char *rel_path, const void *data, size_t size);
int  fat32v_create_file(int vol, const char *rel_path, const void *data, size_t size);
int  fat32v_mkdir(int vol, const char *rel_path);
int  fat32v_delete(int vol, const char *rel_path);
int  fat32v_list(int vol, const char *rel_dir, Fat32DirItem *out_items, int max_out);
void fat32v_get_info(int vol, char *label_out, size_t label_cap, uint64_t *total_kib_out, uint64_t *free_kib_out,
                     const char **part_kind_out, uint64_t *part_lba_out);
int  fat32v_writable(int vol);       /* mounted, and not a locked built-in disk */
uint32_t fat32v_disk_id(int vol);    /* MBR disk id, 0 = none */
int  fat32_internal_is_ours(void);   /* the built-in disk was formatted by MariniOS */
int  fat32_internal_unlock(void);    /* 0 = open until power off, -1 = no FAT32 there, -2 = boot partition, stays locked */
int  fat32_internal_is_foreign_boot(void);
void fat32_internal_lock(void);
void fat32_internal_describe(char *out, size_t cap); /* name, size and partitions, for questions to the user */
void fat32_set_boot_volume(int vol); /* the stick MariniOS was started from */
int  fat32_boot_volume(void);        /* -1 = unknown */
void fat32_use_as_disk(int vol);
int  fat32_disk_volume(void);
uint32_t fat32_change_count(void);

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
