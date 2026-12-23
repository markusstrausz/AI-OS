#include "dev/state.h"

#include "drivers/serial.h"
#include "fs/fat32.h"
#include "fs/vfs.h"
#include "lib/kstring.h"
#include "lib/sync.h"
#include "mm/heap.h"

#define BLK 512u
#define EXTRA_DIR "MARINIOS/"

/* ---- writing ---- */
typedef struct {
    uint8_t *out;    /* NULL: only count */
    size_t   pos, cap;
    int      bad;
    int      skipped;
} Pack;

static void octal(char *d, int digits, uint64_t v)
{
    d[digits] = '\0';
    for (int i = digits - 1; i >= 0; --i) { d[i] = (char)('0' + (v & 7u)); v >>= 3; }
}

static void pack_entry(Pack *p, const char *path, char type, const void *data, size_t size)
{
    size_t need = BLK + ((size + BLK - 1) & ~(size_t)(BLK - 1));
    size_t len = kstrlen(path), cut = 0;
    if (len >= 100) { /* long names: folder part into the prefix field */
        for (size_t i = 0; i < len && i <= 155; ++i)
            if (path[i] == '/' && len - i - 1 < 100) { cut = i; break; }
        if (!cut) { p->skipped++; return; }
    }
    if (p->out) {
        if (p->pos + need > p->cap) { p->bad = 1; return; }
        char *h = (char *)p->out + p->pos;
        kmemset(h, 0, BLK);
        kstrncpy(h, cut ? path + cut + 1 : path, 100);
        if (cut) kmemcpy(h + 345, path, cut);
        octal(h + 100, 7, type == '5' ? 0755 : 0644);
        octal(h + 108, 7, 0);
        octal(h + 116, 7, 0);
        octal(h + 124, 11, size);
        octal(h + 136, 11, 0);
        h[156] = type;
        kmemcpy(h + 257, "ustar", 6);
        kmemcpy(h + 263, "00", 2);
        kmemset(h + 148, ' ', 8);
        uint32_t sum = 0;
        for (uint32_t i = 0; i < BLK; ++i) sum += (uint8_t)h[i];
        octal(h + 148, 6, sum);
        h[155] = ' ';
        if (size) kmemcpy(h + BLK, data, size);
        if (need > BLK + size) kmemset(h + BLK + size, 0, need - BLK - size);
    }
    p->pos += need;
}

/* Folders that come with the system or lie on other volumes */
static int is_system_dir(const char *n)
{
    static const char *const sys[] = { "bin", "sys", "ramdisk", "tmp", "disk", "usb", "usb2", "usb3", "intern" };
    for (size_t i = 0; i < sizeof(sys) / sizeof(sys[0]); ++i)
        if (kstrcmp(n, sys[i]) == 0) return 1;
    return 0;
}

static void pack_tree(Pack *p, const VfsNode *dir, const char *prefix, int depth)
{
    for (int i = 0; i < dir->child_count; ++i) {
        const VfsNode *n = dir->children[i];
        if (depth == 0 && (n->type != VFS_DIR || is_system_dir(n->name))) continue;
        char path[256];
        if (kstrlen(prefix) + kstrlen(n->name) + 2 >= sizeof(path)) { p->skipped++; continue; }
        ksnprintf(path, sizeof(path), "%s%s", prefix, n->name);
        if (n->type == VFS_DIR) {
            size_t l = kstrlen(path);
            path[l] = '/';
            path[l + 1] = '\0';
            pack_entry(p, path, '5', 0, 0);
            if (depth < 12) pack_tree(p, n, path, depth + 1);
        } else {
            pack_entry(p, path, '0', n->data, n->data ? n->size : 0);
        }
    }
}

static void pack_all(Pack *p, const StateExtra *extra, int n_extra)
{
    for (int i = 0; i < n_extra; ++i) {
        char path[96];
        ksnprintf(path, sizeof(path), EXTRA_DIR "%s", extra[i].name);
        pack_entry(p, path, '0', extra[i].data, extra[i].size);
    }
    pack_tree(p, vfs_root(), "", 0);
}

int state_save(int vol, const StateExtra *extra, int n_extra, size_t *bytes_out)
{
    if (!fat32v_is_mounted(vol)) return -1;
    /* No other task may change files while they are being collected */
    uint64_t f = irq_save();
    Pack p;
    kmemset(&p, 0, sizeof(p));
    pack_all(&p, extra, n_extra);
    size_t total = p.pos + 2u * BLK;
    uint8_t *buf = (uint8_t *)kmalloc(total);
    if (buf) {
        kmemset(&p, 0, sizeof(p));
        p.out = buf;
        p.cap = total - 2u * BLK;
        pack_all(&p, extra, n_extra);
        kmemset(buf + p.pos, 0, total - p.pos);
    }
    irq_restore(f);
    if (!buf || p.bad) { if (buf) kfree(buf); return -2; }
    if (p.skipped) serial_printf("[STATE] %d file(s) with too long names left out\n", p.skipped);
    /* FAT32 writes the new content completely before the directory points to it, so a
     * stick pulled out half way still has the previous state. */
    int rc = fat32v_write_file(vol, STATE_FILE, buf, total);
    kfree(buf);
    if (bytes_out) *bytes_out = total;
    serial_printf("[STATE] save to volume %d: %u bytes, rc=%d\n", vol, (unsigned)total, rc);
    return rc == 0 ? 0 : -1;
}

/* ---- reading ---- */
static uint8_t *g_arc = 0;
static size_t   g_arc_n = 0;

static uint64_t parse_octal(const uint8_t *p, int n)
{
    uint64_t v = 0;
    for (int i = 0; i < n && p[i]; ++i) {
        if (p[i] == ' ') continue;
        if (p[i] < '0' || p[i] > '7') break;
        v = (v << 3) | (uint64_t)(p[i] - '0');
    }
    return v;
}

/* Next entry at *off: 1 = entry, 0 = end, -1 = damaged */
static int next_entry(size_t *off, char *path, size_t cap, char *type, const uint8_t **data, size_t *size)
{
    if (*off + BLK > g_arc_n) return -1;
    const uint8_t *h = g_arc + *off;
    if (h[0] == 0) return 0;
    uint32_t sum = 0;
    for (uint32_t i = 0; i < BLK; ++i) sum += (i >= 148 && i < 156) ? ' ' : h[i];
    if (parse_octal(h + 148, 8) != sum) return -1;
    uint64_t n = parse_octal(h + 124, 12);
    size_t left = g_arc_n - *off - BLK;
    if (n > left) return -1;
    char name[101], pre[156];
    kmemcpy(name, h, 100); name[100] = '\0';
    kmemcpy(pre, h + 345, 155); pre[155] = '\0';
    ksnprintf(path, cap, "%s%s%s", pre, pre[0] ? "/" : "", name);
    *type = h[156] ? (char)h[156] : '0';
    *data = h + BLK;
    *size = (size_t)n;
    *off += BLK + (((size_t)n + BLK - 1) & ~(size_t)(BLK - 1));
    return 1;
}

/* Only plain paths below folders of the user are taken from the file */
static int is_good_path(const char *p)
{
    if (!p[0] || p[0] == '/') return 0;
    char first[32];
    int n = 0;
    while (p[n] && p[n] != '/' && n < 31) { first[n] = p[n]; ++n; }
    first[n] = '\0';
    if (p[n] != '/' || is_system_dir(first)) return 0;
    for (const char *q = p; *q; ++q)
        if (q[0] == '.' && q[1] == '.' && (q == p || q[-1] == '/') && (q[2] == '/' || !q[2])) return 0;
    return 1;
}

int state_open(int vol)
{
    state_close();
    int is_dir = 0;
    if (!fat32v_is_mounted(vol) || fat32v_stat(vol, STATE_FILE, &is_dir, 0) != 0 || is_dir) return -1;
    if (fat32v_read_file(vol, STATE_FILE, &g_arc, &g_arc_n) != 0) { g_arc = 0; return -1; }
    /* Check everything before anything is replaced */
    size_t off = 0, sz;
    char path[256], type;
    const uint8_t *d;
    int rc, any = 0;
    while ((rc = next_entry(&off, path, sizeof(path), &type, &d, &sz)) == 1)
        if (kstrcmp(path, EXTRA_DIR "system.cfg") == 0) any = 1;
    if (rc < 0 || !any) {
        serial_printf("[STATE] volume %d: file is damaged\n", vol);
        state_close();
        return -1;
    }
    return 0;
}

const char *state_extra(const char *name, size_t *size_out)
{
    static char *copy[4];
    static int turn = 0;
    size_t off = 0, sz, l = kstrlen(EXTRA_DIR);
    char path[256], type;
    const uint8_t *d;
    if (!g_arc) return 0;
    while (next_entry(&off, path, sizeof(path), &type, &d, &sz) == 1) {
        if (kstrncmp(path, EXTRA_DIR, l) != 0 || kstrcmp(path + l, name) != 0) continue;
        turn = (turn + 1) & 3;
        if (copy[turn]) kfree(copy[turn]);
        copy[turn] = (char *)kmalloc(sz + 1);
        if (!copy[turn]) return 0;
        kmemcpy(copy[turn], d, sz);
        copy[turn][sz] = '\0';
        if (size_out) *size_out = sz;
        return copy[turn];
    }
    return 0;
}

static void clear_dir(const char *path, int depth)
{
    VfsItem *it = (VfsItem *)kmalloc(VFS_MAX_CHILDREN * sizeof(VfsItem));
    if (!it) return;
    int n = vfs_list_copy(path, it, VFS_MAX_CHILDREN);
    for (int i = 0; i < n; ++i) {
        char full[256];
        ksnprintf(full, sizeof(full), "%s/%s", path, it[i].name);
        if (it[i].type == VFS_DIR && depth < 12) clear_dir(full, depth + 1);
        (void)vfs_delete(full);
    }
    kfree(it);
}

int state_restore_files(void)
{
    if (!g_arc) return -1;
    clear_dir("/home", 0);
    size_t off = 0, sz;
    char path[256], full[260], type;
    const uint8_t *d;
    int count = 0;
    while (next_entry(&off, path, sizeof(path), &type, &d, &sz) == 1) {
        if (kstrncmp(path, EXTRA_DIR, kstrlen(EXTRA_DIR)) == 0 || !is_good_path(path)) continue;
        ksnprintf(full, sizeof(full), "/%s", path);
        size_t l = kstrlen(full);
        while (l > 1 && full[l - 1] == '/') full[--l] = '\0';
        for (size_t i = 1; i < l; ++i) /* folders on the way */
            if (full[i] == '/') { full[i] = '\0'; (void)vfs_mkdir(full); full[i] = '/'; }
        if (type == '5') (void)vfs_mkdir(full);
        else if (type == '0' && vfs_write_file(full, d, sz) == 0) ++count;
    }
    return count;
}

void state_close(void)
{
    if (g_arc) kfree(g_arc);
    g_arc = 0;
    g_arc_n = 0;
}
