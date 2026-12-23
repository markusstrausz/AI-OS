#include "fs/fileops.h"
#include "fs/vfs.h"
#include "lib/kstring.h"

static int protected_path(const char *path)
{
    static const char *const roots[] = { "/", "/disk", "/usb", "/usb2", "/usb3", "/intern" };
    for (size_t i = 0; i < sizeof(roots) / sizeof(roots[0]); ++i)
        if (kstrcmp(path, roots[i]) == 0) return 1;
    return 0;
}

static int valid_path(const char *path)
{
    if (!path || path[0] != '/') return 0;
    if (!path[1]) return 1;
    const char *part = path + 1;
    for (const char *p = part;; ++p) {
        if (*p != '/' && *p != '\0') continue;
        size_t len = (size_t)(p - part);
        if (!len || (len == 1 && part[0] == '.') ||
            (len == 2 && part[0] == '.' && part[1] == '.')) return 0;
        if (!*p) return 1;
        part = p + 1;
    }
}

static int join_path(const char *dir, const char *name, char *out, size_t cap)
{
    size_t dl = kstrlen(dir), nl = kstrlen(name);
    int slash = dl > 0 && dir[dl - 1] != '/';
    if (!dl || !nl || dl + (size_t)slash + nl >= cap) return -1;
    kmemcpy(out, dir, dl);
    if (slash) out[dl++] = '/';
    kmemcpy(out + dl, name, nl + 1);
    return 0;
}

FileOpsResult fileops_copy_file(const char *src, const char *dir, char *out, size_t cap)
{
    if (!valid_path(src) || !valid_path(dir) || !out) return FILEOPS_INVALID;
    if (kstrlen(src) >= FILEOPS_PATH_CAP || kstrlen(dir) >= FILEOPS_PATH_CAP)
        return FILEOPS_PATH_TOO_LONG;
    VfsType type;
    if (vfs_stat(src, &type, 0) != 0 || type != VFS_FILE ||
        vfs_stat(dir, &type, 0) != 0 || type != VFS_DIR) return FILEOPS_INVALID;

    const char *name = src;
    for (const char *p = src; *p; ++p) if (*p == '/') name = p + 1;
    if (!name[0]) return FILEOPS_INVALID;
    char dst[FILEOPS_PATH_CAP], alt[VFS_MAX_NAME];
    if (kstrlen(name) >= sizeof(alt) || join_path(dir, name, dst, sizeof(dst)) != 0)
        return FILEOPS_PATH_TOO_LONG;
    int available = 0;
    for (int i = 0; i < 100; ++i) {
        if (i > 0) {
            if (kstrlen(name) + 5 >= sizeof(alt)) return FILEOPS_PATH_TOO_LONG;
            if (i == 1) ksnprintf(alt, sizeof(alt), "cp_%s", name);
            else ksnprintf(alt, sizeof(alt), "cp%d_%s", i, name);
            if (join_path(dir, alt, dst, sizeof(dst)) != 0) return FILEOPS_PATH_TOO_LONG;
        }
        if (vfs_stat(dst, 0, 0) != 0) { available = 1; break; }
    }
    if (!available) return FILEOPS_NO_NAME;
    if (kstrlen(dst) >= cap) return FILEOPS_PATH_TOO_LONG;

    const void *data = 0;
    size_t size = 0;
    if (vfs_read_file(src, &data, &size) != 0 || (size && !data)) return FILEOPS_READ_ERROR;
    if (vfs_write_new_file(dst, data, size) != 0) return FILEOPS_WRITE_ERROR;
    kstrncpy(out, dst, cap);
    return FILEOPS_OK;
}

FileOpsResult fileops_delete_tree(const char *path)
{
    if (!valid_path(path)) return FILEOPS_INVALID;
    size_t root_len = kstrlen(path);
    if (protected_path(path)) return FILEOPS_PROTECTED;
    if (root_len >= FILEOPS_PATH_CAP) return FILEOPS_PATH_TOO_LONG;

    char current[FILEOPS_PATH_CAP];
    kstrncpy(current, path, sizeof(current));
    for (;;) {
        VfsType type;
        if (vfs_stat(current, &type, 0) != 0) return FILEOPS_DELETE_ERROR;
        if (type == VFS_DIR) {
            VfsItem child;
            int n = vfs_list_copy(current, &child, 1);
            if (n < 0) return FILEOPS_READ_ERROR;
            if (n > 0) {
                if (!child.name[0] || kstrcmp(child.name, ".") == 0 || kstrcmp(child.name, "..") == 0)
                    return FILEOPS_INVALID;
                for (const char *p = child.name; *p; ++p)
                    if (*p == '/') return FILEOPS_INVALID;
                char next[FILEOPS_PATH_CAP];
                if (join_path(current, child.name, next, sizeof(next)) != 0)
                    return FILEOPS_PATH_TOO_LONG;
                kstrncpy(current, next, sizeof(current));
                continue;
            }
        } else if (type != VFS_FILE) {
            return FILEOPS_INVALID;
        }
        if (vfs_delete(current) != 0) return FILEOPS_DELETE_ERROR;
        size_t len = kstrlen(current);
        if (len == root_len) return FILEOPS_OK;
        while (len > root_len && current[len - 1] != '/') --len;
        if (len <= root_len) return FILEOPS_INVALID;
        current[len - 1] = '\0';
    }
}
