#ifndef AIOS_FILEOPS_H
#define AIOS_FILEOPS_H

#include <stddef.h>

#define FILEOPS_PATH_CAP 256

typedef enum {
    FILEOPS_OK = 0,
    FILEOPS_INVALID,
    FILEOPS_PATH_TOO_LONG,
    FILEOPS_NO_NAME,
    FILEOPS_READ_ERROR,
    FILEOPS_WRITE_ERROR,
    FILEOPS_DELETE_ERROR,
    FILEOPS_PROTECTED
} FileOpsResult;

FileOpsResult fileops_copy_file(const char *src, const char *dir, char *out, size_t cap);
FileOpsResult fileops_delete_tree(const char *path);

#endif
