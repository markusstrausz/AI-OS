#include "fs/tar.h"
#include "fs/vfs.h"
#include "lib/kstring.h"

static uint64_t g_ramdisk_bytes = 0;
static int      g_ramdisk_files = 0;

static uint64_t parse_octal(const char *p, size_t len)
{
    uint64_t val = 0;
    for (size_t i = 0; i < len && p[i] != '\0'; ++i) {
        if (p[i] == ' ')
            continue;
        if (p[i] < '0' || p[i] > '7')
            break;
        val = (val << 3) | (uint64_t)(p[i] - '0');
    }
    return val;
}

static void ensure_parent_dirs(const char *full_path)
{
    char tmp[128];
    kstrncpy(tmp, full_path, sizeof(tmp));
    size_t len = kstrlen(tmp);
    for (size_t i = 1; i < len; ++i) {
        if (tmp[i] == '/') {
            tmp[i] = '\0';
            vfs_mkdir(tmp);
            tmp[i] = '/';
        }
    }
}

int tar_load_ramdisk(const void *archive, size_t size, const char *mount_prefix, int *files_loaded)
{
    if (!archive || size < 512)
        return -1;

    const uint8_t *base = (const uint8_t *)archive;
    size_t off = 0;
    int count = 0;

    if (mount_prefix && mount_prefix[0] == '/' && mount_prefix[1] != '\0')
        vfs_mkdir(mount_prefix);

    while (off + 512 <= size) {
        const uint8_t *hdr = base + off;

        /* USTAR ends with two 512-byte zero blocks */
        int all_zero = 1;
        for (int i = 0; i < 512; ++i) {
            if (hdr[i] != 0) {
                all_zero = 0;
                break;
            }
        }
        if (all_zero)
            break;

        const char *name = (const char *)hdr;
        char typeflag = (char)hdr[156];
        uint64_t fsize = parse_octal((const char *)(hdr + 124), 12);
        off += 512;

        if (off + fsize > size)
            break;

        /* Normalize name (strip leading './' or '/') */
        char rel[100];
        kstrncpy(rel, name, sizeof(rel));
        const char *p = rel;
        if (p[0] == '.' && p[1] == '/') p += 2;
        while (*p == '/') p++;

        /* Strip trailing slash for dirs */
        char clean[100];
        kstrncpy(clean, p, sizeof(clean));
        size_t clen = kstrlen(clean);
        while (clen > 0 && clean[clen - 1] == '/') {
            clean[--clen] = '\0';
        }

        if (clean[0] != '\0') {
            char vfs_path[128];
            if (!mount_prefix || kstrcmp(mount_prefix, "/") == 0) {
                ksnprintf(vfs_path, sizeof(vfs_path), "/%s", clean);
            } else {
                ksnprintf(vfs_path, sizeof(vfs_path), "%s/%s", mount_prefix, clean);
            }

            if (typeflag == '5') {
                ensure_parent_dirs(vfs_path);
                vfs_mkdir(vfs_path);
            } else if (typeflag == '0' || typeflag == '\0') {
                ensure_parent_dirs(vfs_path);
                if (vfs_create_file(vfs_path, base + off, (size_t)fsize))
                    ++count;
            }
        }

        size_t padded = (size_t)((fsize + 511ULL) & ~511ULL);
        off += padded;
    }

    g_ramdisk_bytes += (uint64_t)size;
    g_ramdisk_files += count;
    if (files_loaded)
        *files_loaded = count;
    return 0;
}

uint64_t tar_ramdisk_bytes(void)
{
    return g_ramdisk_bytes;
}

int tar_ramdisk_files(void)
{
    return g_ramdisk_files;
}
