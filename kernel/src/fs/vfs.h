#ifndef AIOS_VFS_H
#define AIOS_VFS_H

#include <stddef.h>
#include <stdint.h>

#define VFS_MAX_NAME     192
#define VFS_MAX_CHILDREN 64
#define VFS_LIST_MAX     512

typedef enum {
    VFS_FILE = 1,
    VFS_DIR  = 2
} VfsType;

typedef struct VfsNode {
    char            name[VFS_MAX_NAME];
    VfsType         type;
    uint16_t        mode;   /* POSIX-style permissions (e.g. 0755 dir, 0644 file) */
    uint16_t        uid;
    uint16_t        gid;
    uint8_t        *data;
    size_t          size;
    size_t          capacity;
    struct VfsNode *parent;
    struct VfsNode *children[VFS_MAX_CHILDREN];
    int             child_count;
} VfsNode;

typedef struct {
    char    name[VFS_MAX_NAME];
    VfsType type;
    size_t  size;
} VfsItem;

void     vfs_init(void);
VfsNode *vfs_root(void);
VfsNode *vfs_resolve(const char *path);
VfsNode *vfs_mkdir(const char *path);
VfsNode *vfs_create_file(const char *path, const void *data, size_t size);
int      vfs_write_file(const char *path, const void *data, size_t size);
int      vfs_write_new_file(const char *path, const void *data, size_t size);
int      vfs_read_file(const char *path, const void **data_out, size_t *size_out);
int      vfs_stat(const char *path, VfsType *type_out, size_t *size_out);
int      vfs_list(const char *dir_path, VfsNode **out_nodes, int max_out);
int      vfs_list_copy(const char *dir_path, VfsItem *out, int max_out); /* safe against changes meanwhile */
uint32_t vfs_change_count(void);
uint32_t vfs_memory_changes(void); /* without what is written directly to FAT32 volumes */
int      vfs_delete(const char *path);

#endif
