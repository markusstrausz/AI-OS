#include "fs/fileops.h"
#include "fs/vfs.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    char path[FILEOPS_PATH_CAP];
    VfsType type;
    unsigned char data[32];
    size_t size;
    int active;
} TestNode;

static TestNode nodes[160];
static const char *fail_delete;
static const char *fail_list;
static const char *hide_stat;

static TestNode *find(const char *path)
{
    for (size_t i = 0; i < sizeof(nodes) / sizeof(nodes[0]); ++i)
        if (nodes[i].active && strcmp(nodes[i].path, path) == 0) return &nodes[i];
    return 0;
}

static TestNode *add(const char *path, VfsType type, const void *data, size_t size)
{
    assert(!find(path) && strlen(path) < FILEOPS_PATH_CAP && size <= sizeof(nodes[0].data));
    for (size_t i = 0; i < sizeof(nodes) / sizeof(nodes[0]); ++i) {
        if (nodes[i].active) continue;
        strcpy(nodes[i].path, path);
        nodes[i].type = type;
        nodes[i].size = size;
        nodes[i].active = 1;
        if (size) memcpy(nodes[i].data, data, size);
        return &nodes[i];
    }
    assert(0);
    return 0;
}

int vfs_stat(const char *path, VfsType *type, size_t *size)
{
    TestNode *n = find(path);
    if (!n || (hide_stat && strcmp(path, hide_stat) == 0)) return -1;
    if (type) *type = n->type;
    if (size) *size = n->size;
    return 0;
}

int vfs_read_file(const char *path, const void **data, size_t *size)
{
    TestNode *n = find(path);
    if (!n || n->type != VFS_FILE) return -1;
    *data = n->data;
    *size = n->size;
    return 0;
}

int vfs_write_new_file(const char *path, const void *data, size_t size)
{
    if (find(path) || size > sizeof(nodes[0].data)) return -1;
    add(path, VFS_FILE, data, size);
    return 0;
}

int vfs_list_copy(const char *path, VfsItem *out, int max)
{
    TestNode *dir = find(path);
    if (!dir || dir->type != VFS_DIR || max < 1 ||
        (fail_list && strcmp(path, fail_list) == 0)) return -1;
    size_t len = strlen(path);
    for (size_t i = 0; i < sizeof(nodes) / sizeof(nodes[0]); ++i) {
        const char *name = nodes[i].path + len;
        if (!nodes[i].active || strncmp(nodes[i].path, path, len) != 0 ||
            *name++ != '/' || !*name || strchr(name, '/')) continue;
        strcpy(out->name, name);
        out->type = nodes[i].type;
        out->size = nodes[i].size;
        return 1;
    }
    return 0;
}

int vfs_delete(const char *path)
{
    TestNode *n = find(path);
    if (!n || (fail_delete && strcmp(path, fail_delete) == 0)) return -1;
    n->active = 0;
    return 0;
}

int main(void)
{
    char out[FILEOPS_PATH_CAP];
    const unsigned char bytes[] = { 0, 1, 0xff, 2 };
    add("/home", VFS_DIR, 0, 0);
    add("/home/dest", VFS_DIR, 0, 0);
    add("/home/a", VFS_FILE, bytes, sizeof(bytes));
    assert(fileops_copy_file("/home/a", "/home/dest", out, sizeof(out)) == FILEOPS_OK);
    assert(strcmp(out, "/home/dest/a") == 0 && find(out)->size == sizeof(bytes));
    assert(memcmp(find(out)->data, bytes, sizeof(bytes)) == 0);
    assert(fileops_copy_file("/home/a", "/home/dest", out, sizeof(out)) == FILEOPS_OK);
    assert(strcmp(out, "/home/dest/cp_a") == 0);
    assert(fileops_copy_file("/home/a", "/home/dest", out, sizeof(out)) == FILEOPS_OK);
    assert(strcmp(out, "/home/dest/cp2_a") == 0);
    assert(fileops_copy_file("/home/dest", "/home", out, sizeof(out)) == FILEOPS_INVALID);
    assert(fileops_copy_file("/home/a", "/home/dest", out, 2) == FILEOPS_PATH_TOO_LONG);
    hide_stat = "/home/dest/a";
    assert(fileops_copy_file("/home/a", "/home/dest", out, sizeof(out)) == FILEOPS_WRITE_ERROR);
    assert(memcmp(find("/home/dest/a")->data, bytes, sizeof(bytes)) == 0);
    hide_stat = 0;
    for (int i = 3; i < 100; ++i) {
        char path[64];
        snprintf(path, sizeof(path), "/home/dest/cp%d_a", i);
        add(path, VFS_FILE, bytes, sizeof(bytes));
    }
    assert(fileops_copy_file("/home/a", "/home/dest", out, sizeof(out)) == FILEOPS_NO_NAME);
    assert(memcmp(find("/home/dest/a")->data, bytes, sizeof(bytes)) == 0);

    add("/home/tree", VFS_DIR, 0, 0);
    add("/home/tree/sub", VFS_DIR, 0, 0);
    add("/home/tree/sub/deep", VFS_DIR, 0, 0);
    add("/home/tree/sub/deep/a", VFS_FILE, bytes, sizeof(bytes));
    add("/home/tree/other", VFS_FILE, 0, 0);
    assert(fileops_delete_tree("/home/tree") == FILEOPS_OK);
    assert(!find("/home/tree") && !find("/home/tree/sub/deep/a"));
    assert(find("/home/a") && find("/home/dest/a"));
    assert(fileops_delete_tree("/") == FILEOPS_PROTECTED);
    assert(fileops_delete_tree("/disk") == FILEOPS_PROTECTED);
    assert(fileops_delete_tree("/home/../disk") == FILEOPS_INVALID);
    assert(fileops_delete_tree("/home//a") == FILEOPS_INVALID);
    add("/home/error", VFS_DIR, 0, 0);
    add("/home/error/a", VFS_FILE, bytes, sizeof(bytes));
    fail_list = "/home/error";
    assert(fileops_delete_tree("/home/error") == FILEOPS_READ_ERROR);
    assert(find("/home/error/a"));
    fail_list = 0;
    fail_delete = "/home/error/a";
    assert(fileops_delete_tree("/home/error") == FILEOPS_DELETE_ERROR);
    assert(find("/home/error") && find("/home/error/a"));
    puts("fileops tests passed");
    return 0;
}
