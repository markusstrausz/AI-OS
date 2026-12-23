#include "vfs.h"
#include "fat32.h"
#include "../lib/kstring.h"
#include "../lib/png.h"
#include "../lib/sync.h"
#include "../mm/heap.h"

extern const uint8_t embedded_hello_elf[];
extern const uint64_t embedded_hello_elf_size;
extern const uint8_t embedded_counter_elf[];
extern const uint64_t embedded_counter_elf_size;
extern const uint8_t embedded_py_elf[];
extern const uint64_t embedded_py_elf_size;
extern const uint8_t embedded_snake_elf[];
extern const uint64_t embedded_snake_elf_size;
extern const uint8_t embedded_tetris_elf[];
extern const uint64_t embedded_tetris_elf_size;
extern const uint8_t embedded_pong_elf[];
extern const uint64_t embedded_pong_elf_size;
extern const uint8_t embedded_breakout_elf[];
extern const uint64_t embedded_breakout_elf_size;
extern const uint8_t embedded_player_elf[];
extern const uint64_t embedded_player_elf_size;
extern const uint8_t embedded_writer_elf[];
extern const uint64_t embedded_writer_elf_size;
extern const uint8_t embedded_htmled_elf[];
extern const uint64_t embedded_htmled_elf_size;
extern const uint8_t embedded_calc_elf[];
extern const uint64_t embedded_calc_elf_size;
extern const uint8_t embedded_paint_elf[];
extern const uint64_t embedded_paint_elf_size;
extern const uint8_t embedded_browser_elf[];
extern const uint64_t embedded_browser_elf_size;
extern const uint8_t embedded_viewer_elf[];
extern const uint64_t embedded_viewer_elf_size;
extern const uint8_t embedded_ray3d_elf[];
extern const uint64_t embedded_ray3d_elf_size;
extern const uint8_t embedded_studio_elf[];
extern const uint64_t embedded_studio_elf_size;

static VfsNode *g_root = 0;
static Spinlock g_vfs_lock = {0};
static VfsNode  g_disk_list_nodes[VFS_LIST_MAX];
static VfsNode  g_disk_file_node;
#define DISK_BUF_RING 4
static uint8_t *g_disk_file_bufs[DISK_BUF_RING];
static int      g_disk_buf_idx = 0;

static volatile uint32_t g_vfs_changes = 0;

/* Which mounted FAT32 volume a path lies on (-1 = in memory), and the path inside it */
static int vol_path(const char *path, const char **rel)
{
    static const struct { const char *at; int vol; } mounts[] = {
        { "/disk", -1 }, { "/usb", 1 }, { "/usb2", 2 }, { "/usb3", 3 }, { "/intern", 0 }
    };
    *rel = 0;
    if (!path) return -1;
    for (int i = 0; i < 5; ++i) {
        size_t n = kstrlen(mounts[i].at);
        if (kstrncmp(path, mounts[i].at, n) != 0 || (path[n] != '\0' && path[n] != '/')) continue;
        int vol = mounts[i].vol < 0 ? fat32_disk_volume() : mounts[i].vol;
        if (!fat32v_is_mounted(vol) || (i == 4 && fat32_disk_volume() == 0)) return -1;
        *rel = path[n] ? path + n : "/";
        return vol;
    }
    return -1;
}

uint32_t vfs_memory_changes(void) { return g_vfs_changes; }
uint32_t vfs_change_count(void) { return g_vfs_changes + fat32_change_count(); }

static VfsNode *alloc_node(const char *name, VfsType type, VfsNode *parent)
{
    VfsNode *n = (VfsNode *)kcalloc(1, sizeof(VfsNode));
    if (!n)
        return 0;
    kstrncpy(n->name, name, sizeof(n->name));
    n->type   = type;
    n->mode   = (type == VFS_DIR) ? 0755u : 0644u;
    n->uid    = 0;
    n->gid    = 0;
    n->parent = parent;
    return n;
}

static VfsNode *find_child(VfsNode *dir, const char *name)
{
    if (!dir || dir->type != VFS_DIR)
        return 0;
    for (int i = 0; i < dir->child_count; ++i) {
        if (kstrcmp(dir->children[i]->name, name) == 0)
            return dir->children[i];
    }
    return 0;
}

static int split_parent_and_leaf(const char *path, VfsNode **parent_out, char *leaf_out)
{
    if (!path || path[0] != '/')
        return -1;
    char copy[256];
    kstrncpy(copy, path, sizeof(copy));
    size_t len = kstrlen(copy);
    while (len > 1 && copy[len - 1] == '/')
        copy[--len] = '\0';
    if (kstrcmp(copy, "/") == 0)
        return -1;

    char *last_slash = 0;
    for (size_t i = 0; i < len; ++i) {
        if (copy[i] == '/')
            last_slash = &copy[i];
    }
    if (!last_slash || last_slash[1] == '\0')
        return -1;

    kstrncpy(leaf_out, last_slash + 1, VFS_MAX_NAME);
    if (last_slash == copy) {
        *parent_out = g_root;
        return 0;
    }
    *last_slash = '\0';
    VfsNode *parent = vfs_resolve(copy);
    if (!parent || parent->type != VFS_DIR)
        return -1;
    *parent_out = parent;
    return 0;
}

VfsNode *vfs_root(void)
{
    return g_root;
}

VfsNode *vfs_resolve(const char *path)
{
    if (!g_root || !path || path[0] == '\0')
        return 0;
    if (kstrcmp(path, "/") == 0)
        return g_root;

    VfsNode *cur = g_root;
    const char *p = path;
    if (*p == '/')
        ++p;

    while (*p) {
        char part[VFS_MAX_NAME];
        size_t idx = 0;
        while (*p && *p != '/') {
            if (idx + 1 < sizeof(part))
                part[idx++] = *p;
            ++p;
        }
        part[idx] = '\0';
        while (*p == '/')
            ++p;
        if (idx == 0 || kstrcmp(part, ".") == 0)
            continue;
        if (kstrcmp(part, "..") == 0) {
            if (cur->parent)
                cur = cur->parent;
            continue;
        }
        cur = find_child(cur, part);
        if (!cur)
            return 0;
    }
    return cur;
}

VfsNode *vfs_mkdir(const char *path)
{
    g_vfs_changes++;
    const char *disk_rel;
    int vol = vol_path(path, &disk_rel);
    if (vol >= 0) {
        if (kstrcmp(disk_rel, "/") == 0)
            return vfs_resolve("/disk");
        if (fat32v_mkdir(vol, disk_rel) == 0)
            return vfs_resolve("/disk");
        return 0;
    }
    uint64_t f = spinlock_acquire(&g_vfs_lock);
    VfsNode *existing = vfs_resolve(path);
    if (existing) {
        spinlock_release(&g_vfs_lock, f);
        return (existing->type == VFS_DIR) ? existing : 0;
    }
    VfsNode *parent = 0;
    char leaf[VFS_MAX_NAME];
    if (split_parent_and_leaf(path, &parent, leaf) != 0 || parent->child_count >= VFS_MAX_CHILDREN) {
        spinlock_release(&g_vfs_lock, f);
        return 0;
    }
    VfsNode *dir = alloc_node(leaf, VFS_DIR, parent);
    if (dir)
        parent->children[parent->child_count++] = dir;
    spinlock_release(&g_vfs_lock, f);
    return dir;
}

static VfsNode *create_file(const char *path, const void *data, size_t size, int exclusive)
{
    g_vfs_changes++;
    const char *disk_rel;
    int vol = vol_path(path, &disk_rel);
    if (vol >= 0) {
        int rc = exclusive ? fat32v_create_file(vol, disk_rel, data, size)
                           : fat32v_write_file(vol, disk_rel, data, size);
        if (rc == 0) {
            g_disk_file_node.type = VFS_FILE;
            g_disk_file_node.size = size;
            return &g_disk_file_node;
        }
        return 0;
    }
    uint64_t f = spinlock_acquire(&g_vfs_lock);
    VfsNode *existing = vfs_resolve(path);
    if (existing) {
        if (exclusive || existing->type != VFS_FILE || size == (size_t)-1) {
            spinlock_release(&g_vfs_lock, f);
            return 0;
        }
        uint8_t *buf = (uint8_t *)kmalloc(size + 1);
        if (!buf) {
            spinlock_release(&g_vfs_lock, f);
            return 0;
        }
        if (size > 0 && data)
            kmemcpy(buf, data, size);
        buf[size] = '\0';
        if (existing->data)
            kfree(existing->data);
        existing->data     = buf;
        existing->size     = size;
        existing->capacity = size + 1;
        spinlock_release(&g_vfs_lock, f);
        return existing;
    }
    VfsNode *parent = 0;
    char leaf[VFS_MAX_NAME];
    if (split_parent_and_leaf(path, &parent, leaf) != 0 || parent->child_count >= VFS_MAX_CHILDREN) {
        spinlock_release(&g_vfs_lock, f);
        return 0;
    }
    VfsNode *file = alloc_node(leaf, VFS_FILE, parent);
    if (!file) {
        spinlock_release(&g_vfs_lock, f);
        return 0;
    }
    if (size > 0 && data) {
        if (size == (size_t)-1) {
            kfree(file);
            spinlock_release(&g_vfs_lock, f);
            return 0;
        }
        file->data = (uint8_t *)kmalloc(size + 1);
        if (!file->data) {
            kfree(file);
            spinlock_release(&g_vfs_lock, f);
            return 0;
        }
        kmemcpy(file->data, data, size);
        file->data[size] = '\0';
        file->size = size;
        file->capacity = size + 1;
    }
    parent->children[parent->child_count++] = file;
    spinlock_release(&g_vfs_lock, f);
    return file;
}

VfsNode *vfs_create_file(const char *path, const void *data, size_t size)
{
    return create_file(path, data, size, 0);
}

int vfs_write_new_file(const char *path, const void *data, size_t size)
{
    return create_file(path, data, size, 1) ? 0 : -1;
}

int vfs_write_file(const char *path, const void *data, size_t size)
{
    g_vfs_changes++;
    const char *disk_rel;
    int vol = vol_path(path, &disk_rel);
    if (vol >= 0) {
        return fat32v_write_file(vol, disk_rel, data, size);
    }
    uint64_t f = spinlock_acquire(&g_vfs_lock);
    VfsNode *file = vfs_resolve(path);
    if (!file) {
        spinlock_release(&g_vfs_lock, f);
        return vfs_create_file(path, data, size) ? 0 : -1;
    }
    if (file->type != VFS_FILE || size == (size_t)-1) {
        spinlock_release(&g_vfs_lock, f);
        return -1;
    }
    uint8_t *buf = (uint8_t *)kmalloc(size + 1);
    if (!buf) {
        spinlock_release(&g_vfs_lock, f);
        return -1;
    }
    if (size > 0 && data)
        kmemcpy(buf, data, size);
    buf[size] = '\0';
    if (file->data)
        kfree(file->data);
    file->data     = buf;
    file->size     = size;
    file->capacity = size + 1;
    spinlock_release(&g_vfs_lock, f);
    return 0;
}

int vfs_read_file(const char *path, const void **data_out, size_t *size_out)
{
    const char *disk_rel;
    int vol = vol_path(path, &disk_rel);
    if (vol >= 0) {
        uint8_t *buf = 0;
        size_t sz = 0;
        if (fat32v_read_file(vol, disk_rel, &buf, &sz) != 0)
            return -1;
        uint64_t f = spinlock_acquire(&g_vfs_lock);
        int slot = g_disk_buf_idx;
        g_disk_buf_idx = (g_disk_buf_idx + 1) % DISK_BUF_RING;
        if (g_disk_file_bufs[slot])
            kfree(g_disk_file_bufs[slot]);
        g_disk_file_bufs[slot] = buf;
        if (data_out) *data_out = g_disk_file_bufs[slot];
        if (size_out) *size_out = sz;
        spinlock_release(&g_vfs_lock, f);
        return 0;
    }
    uint64_t f = spinlock_acquire(&g_vfs_lock);
    VfsNode *file = vfs_resolve(path);
    if (!file || file->type != VFS_FILE) {
        spinlock_release(&g_vfs_lock, f);
        return -1;
    }
    if (data_out) *data_out = file->data;
    if (size_out) *size_out = file->size;
    spinlock_release(&g_vfs_lock, f);
    return 0;
}

int vfs_stat(const char *path, VfsType *type_out, size_t *size_out)
{
    const char *disk_rel;
    int vol = vol_path(path, &disk_rel);
    if (vol >= 0) {
        int is_dir = 0;
        size_t sz = 0;
        if (fat32v_stat(vol, disk_rel, &is_dir, &sz) != 0)
            return -1;
        if (type_out) *type_out = is_dir ? VFS_DIR : VFS_FILE;
        if (size_out) *size_out = sz;
        return 0;
    }
    uint64_t f = spinlock_acquire(&g_vfs_lock);
    VfsNode *n = vfs_resolve(path);
    if (!n) {
        spinlock_release(&g_vfs_lock, f);
        return -1;
    }
    if (type_out) *type_out = n->type;
    if (size_out) *size_out = n->size;
    spinlock_release(&g_vfs_lock, f);
    return 0;
}

int vfs_list(const char *dir_path, VfsNode **out_nodes, int max_out)
{
    const char *disk_rel;
    int vol = vol_path(dir_path, &disk_rel);
    if (vol >= 0) {
        int cap = (max_out < VFS_LIST_MAX) ? max_out : VFS_LIST_MAX;
        if (cap <= 0) return -1;
        Fat32DirItem *items = (Fat32DirItem *)kmalloc((size_t)cap * sizeof(Fat32DirItem));
        if (!items) return -1;
        int n = fat32v_list(vol, disk_rel, items, cap);
        if (n < 0) {
            kfree(items);
            return -1;
        }
        uint64_t f = spinlock_acquire(&g_vfs_lock);
        for (int i = 0; i < n; ++i) {
            kmemset(&g_disk_list_nodes[i], 0, sizeof(VfsNode));
            kstrncpy(g_disk_list_nodes[i].name, items[i].name, VFS_MAX_NAME);
            g_disk_list_nodes[i].type = items[i].is_dir ? VFS_DIR : VFS_FILE;
            g_disk_list_nodes[i].mode = items[i].is_dir ? 0755u : 0644u;
            g_disk_list_nodes[i].size = items[i].size;
            out_nodes[i] = &g_disk_list_nodes[i];
        }
        spinlock_release(&g_vfs_lock, f);
        kfree(items);
        return n;
    }
    uint64_t f = spinlock_acquire(&g_vfs_lock);
    VfsNode *dir = vfs_resolve(dir_path);
    if (!dir || dir->type != VFS_DIR) {
        spinlock_release(&g_vfs_lock, f);
        return -1;
    }
    int count = 0;
    for (int i = 0; i < dir->child_count && count < max_out; ++i)
        out_nodes[count++] = dir->children[i];
    spinlock_release(&g_vfs_lock, f);
    return count;
}

int vfs_list_copy(const char *dir_path, VfsItem *out, int max_out)
{
    const char *disk_rel;
    int vol = vol_path(dir_path, &disk_rel);
    if (max_out <= 0) return -1;
    if (vol >= 0) {
        Fat32DirItem *items = (Fat32DirItem *)kmalloc((size_t)max_out * sizeof(Fat32DirItem));
        if (!items) return -1;
        int n = fat32v_list(vol, disk_rel, items, max_out);
        for (int i = 0; i < n; ++i) {
            if (kstrlen(items[i].name) >= sizeof(out[i].name)) {
                kfree(items);
                return -1;
            }
            kstrncpy(out[i].name, items[i].name, sizeof(out[i].name));
            out[i].type = items[i].is_dir ? VFS_DIR : VFS_FILE;
            out[i].size = items[i].size;
        }
        kfree(items);
        return n;
    }
    uint64_t f = spinlock_acquire(&g_vfs_lock);
    VfsNode *dir = vfs_resolve(dir_path);
    int n = -1;
    if (dir && dir->type == VFS_DIR) {
        for (n = 0; n < dir->child_count && n < max_out; ++n) {
            kstrncpy(out[n].name, dir->children[n]->name, sizeof(out[n].name));
            out[n].type = dir->children[n]->type;
            out[n].size = dir->children[n]->size;
        }
    }
    spinlock_release(&g_vfs_lock, f);
    return n;
}

int vfs_delete(const char *path)
{
    g_vfs_changes++;
    const char *disk_rel;
    int vol = vol_path(path, &disk_rel);
    if (vol >= 0) {
        return fat32v_delete(vol, disk_rel);
    }
    uint64_t f = spinlock_acquire(&g_vfs_lock);
    VfsNode *node = vfs_resolve(path);
    if (!node || node == g_root || (node->type == VFS_DIR && node->child_count > 0)) {
        spinlock_release(&g_vfs_lock, f);
        return -1;
    }
    VfsNode *parent = node->parent;
    if (!parent) {
        spinlock_release(&g_vfs_lock, f);
        return -1;
    }
    for (int i = 0; i < parent->child_count; ++i) {
        if (parent->children[i] == node) {
            for (int j = i; j + 1 < parent->child_count; ++j)
                parent->children[j] = parent->children[j + 1];
            --parent->child_count;
            break;
        }
    }
    if (node->data)
        kfree(node->data);
    kfree(node);
    spinlock_release(&g_vfs_lock, f);
    return 0;
}

void vfs_init(void)
{
    g_root = alloc_node("/", VFS_DIR, 0);
    vfs_mkdir("/sys");
    vfs_mkdir("/bin");
    vfs_mkdir("/home");
    vfs_mkdir("/tmp");
    vfs_mkdir("/disk");

    const char *readme =
        "MariniOS v1.2 - Eigenentwickeltes 64-Bit x86-64 Betriebssystem (Markus + Gemini)\n"
        "------------------------------------------------------------------------------\n"
        "Architektur: Higher-Half Monolithic Kernel (Limine + UEFI/BIOS)\n"
        "Speicher:    PMM + VMM (4-Level Paging, W^X) + Kernel Heap\n"
        "Multitask:   Preemptive Round-Robin Scheduler (IRQ0 + Ring 3)\n"
        "Dateisystem: In-Memory VFS + FAT32 (AHCI SATA & NVMe PCIe)\n"
        "Userland:    ELF64 Loader + SYSCALL/SYSRET & int 0x80\n"
        "GUI:         Double-Buffered Prism Glass Compositor\n";
    vfs_create_file("/readme.txt", readme, kstrlen(readme));

    const char *about =
        "Kernel: MariniOS x86-64\n"
        "Compiler: Clang + LLD + NASM\n"
        "Bootloader: Limine v9\n";
    vfs_create_file("/sys/about.txt", about, kstrlen(about));

    const char *notes =
        "Willkommen in MariniOS Notes!\n"
        "Du kannst diese Datei im Terminal mit 'cat /home/notes.txt' lesen\n"
        "oder im Notepad/Writer bearbeiten und speichern.\n"
        "\nTipp: Im Terminal 'run /bin/hello.elf' oder 'sh /home/demo.sh' eingeben!";
    vfs_create_file("/home/notes.txt", notes, kstrlen(notes));

    const char *sample_c =
        "// MariniOS Self-Hosted C Program (/home/hello_dev.c)\n"
        "int fib(int n) {\n"
        "    if (n <= 1) return n;\n"
        "    return fib(n - 1) + fib(n - 2);\n"
        "}\n\n"
        "int main() {\n"
        "    print(\"[C-IDE] Self-compiled Ring-3 app! PID=\");\n"
        "    print_int(getpid());\n"
        "    print(\" fib(8)=\");\n"
        "    print_int(fib(8));\n"
        "    print(\"\\n\");\n"
        "    return 0;\n"
        "}\n";
    vfs_create_file("/home/hello_dev.c", sample_c, kstrlen(sample_c));

    const char *gui_c =
        "// MariniOS Self-Hosted GUI App (/home/gui_demo.c)\n"
        "int main() {\n"
        "    win_open(\"CC Native GUI\", 320, 220);\n"
        "    win_clear(0x0B1220);\n"
        "    win_rect(20, 20, 280, 40, 0x1D4ED8);\n"
        "    win_rect(40, 80, 100, 90, 0x38BDF8);\n"
        "    win_rect(170, 80, 110, 90, 0x4ADE80);\n"
        "    win_flush();\n"
        "    sleep_ms(1200);\n"
        "    win_close();\n"
        "    return 0;\n"
        "}\n";
    vfs_create_file("/home/gui_demo.c", gui_c, kstrlen(gui_c));

    const char *start_html =
        "<html><head><title>MariniOS Startpage</title></head><body>\n"
        "<h1>MariniOS Web Browser</h1>\n"
        "<img src=\"file:///home/badge.png\">\n"
        "<p style=\"color:#38BDF8\">Willkommen im HTTPS/TLS-1.2, PNG &amp; HTML-Browser von MariniOS (Markus + Gemini).</p>\n"
        "<h2>Schnellstart</h2>\n"
        "<li>Gib oben eine <b>https://...</b> oder <b>http://127.0.0.1:8080/</b> URL ein!</li>\n"
        "<li>Lokale Dateien: <a href=\"file:///ramdisk/live-ram-info.txt\">Live-RAM Info</a> | "
        "<a href=\"file:///home/hello_dev.c\">hello_dev.c</a></li>\n"
        "<p>Netzwerkstack: e1000/RTL8139, DHCP, DNS, NTP, TCP, TLS 1.3 &amp; httpd.</p>\n"
        "</body></html>\n";
    vfs_create_file("/home/welcome.html", start_html, kstrlen(start_html));

    const char *demo_sh =
        "# MariniOS Shell Script (/home/demo.sh)\n"
        "echo [demo.sh] MariniOS Script gestartet!\n"
        "fetch\n"
        "ls /bin | wc\n";
    vfs_create_file("/home/demo.sh", demo_sh, kstrlen(demo_sh));

    /* Generate a compact 96x64 24-bit BMP artwork (/home/prism.bmp) for Browser & Viewer */
    {
        uint32_t bw = 96u, bh = 64u;
        uint32_t tot = 54u + bw * bh * 3u;
        uint8_t *bmp = (uint8_t *)kcalloc(1, tot);
        if (bmp) {
            bmp[0] = 'B'; bmp[1] = 'M';
            kmemcpy(bmp + 2, &tot, 4);
            uint32_t off = 54u, dib = 40u, ib = bw * bh * 3u;
            uint16_t pl = 1u, bpp = 24u;
            kmemcpy(bmp + 10, &off, 4); kmemcpy(bmp + 14, &dib, 4);
            kmemcpy(bmp + 18, &bw, 4);  kmemcpy(bmp + 22, &bh, 4);
            kmemcpy(bmp + 26, &pl, 2);  kmemcpy(bmp + 28, &bpp, 2);
            kmemcpy(bmp + 34, &ib, 4);
            for (uint32_t y = 0; y < bh; ++y) {
                uint32_t sy = bh - 1u - y;
                for (uint32_t x = 0; x < bw; ++x) {
                    uint8_t r = (uint8_t)(16u + (x * 180u) / bw);
                    uint8_t g = (uint8_t)(40u + (sy * 170u) / bh);
                    uint8_t b = 230u;
                    if (sy > 10 && sy < 54 && (int32_t)x >= 48 - (int32_t)(sy - 10) / 2 &&
                        (int32_t)x <= 48 + (int32_t)(sy - 10) / 2) {
                        r = 250; g = 210; b = 60;
                    }
                    uint32_t idx = 54u + (y * bw + x) * 3u;
                    bmp[idx + 0] = b; bmp[idx + 1] = g; bmp[idx + 2] = r;
                }
            }
            vfs_create_file("/home/prism.bmp", bmp, tot);
            kfree(bmp);
        }
    }

    const char *hello_py =
        "# AI-OS Python 3 Sample (/home/hello.py)\n"
        "import math, os\n\n"
        "def fib(n):\n"
        "    a, b = 0, 1\n"
        "    for _ in range(n):\n"
        "        a, b = b, a + b\n"
        "    return a\n\n"
        "print('Hello from AI-OS Python! PID =', os.getpid())\n"
        "print('fib(12) =', fib(12), '| sqrt(2) =', math.sqrt(2))\n"
        "squares = [x * x for x in range(1, 8)]\n"
        "print('squares =', squares)\n";
    vfs_create_file("/home/hello.py", hello_py, kstrlen(hello_py));

    const char *gfx_py =
        "# AI-OS Python Graphics Demo (/home/demo_gfx.py)\n"
        "import gfx, math, time\n\n"
        "gfx.open('Python Spirograph', 340, 260)\n"
        "gfx.clear(0x0B1220)\n"
        "for i in range(360):\n"
        "    a = i * math.pi / 180.0\n"
        "    x = int(170 + 95 * math.cos(a * 3))\n"
        "    y = int(130 + 95 * math.sin(a * 2))\n"
        "    gfx.circle(x, y, 3, 0x38BDF8 if i % 2 == 0 else 0xF472B6)\n"
        "gfx.text(72, 16, 0x4ADE80, 1, 'MariniOS Python GFX Demo')\n"
        "gfx.flush()\n"
        "time.sleep(3.0)\n";
    vfs_create_file("/home/demo_gfx.py", gfx_py, kstrlen(gfx_py));

    if (embedded_hello_elf_size > 0)
        vfs_create_file("/bin/hello.elf", embedded_hello_elf, (size_t)embedded_hello_elf_size);
    if (embedded_counter_elf_size > 0)
        vfs_create_file("/bin/counter.elf", embedded_counter_elf, (size_t)embedded_counter_elf_size);
    if (embedded_py_elf_size > 0)
        vfs_create_file("/bin/py.elf", embedded_py_elf, (size_t)embedded_py_elf_size);
    if (embedded_snake_elf_size > 0)
        vfs_create_file("/bin/snake.elf", embedded_snake_elf, (size_t)embedded_snake_elf_size);
    if (embedded_tetris_elf_size > 0)
        vfs_create_file("/bin/tetris.elf", embedded_tetris_elf, (size_t)embedded_tetris_elf_size);
    if (embedded_pong_elf_size > 0)
        vfs_create_file("/bin/pong.elf", embedded_pong_elf, (size_t)embedded_pong_elf_size);
    if (embedded_breakout_elf_size > 0)
        vfs_create_file("/bin/breakout.elf", embedded_breakout_elf, (size_t)embedded_breakout_elf_size);
    if (embedded_player_elf_size > 0)
        vfs_create_file("/bin/player.elf", embedded_player_elf, (size_t)embedded_player_elf_size);
    if (embedded_writer_elf_size > 0)
        vfs_create_file("/bin/writer.elf", embedded_writer_elf, (size_t)embedded_writer_elf_size);
    if (embedded_htmled_elf_size > 0)
        vfs_create_file("/bin/htmled.elf", embedded_htmled_elf, (size_t)embedded_htmled_elf_size);
    if (embedded_calc_elf_size > 0)
        vfs_create_file("/bin/calc.elf", embedded_calc_elf, (size_t)embedded_calc_elf_size);
    if (embedded_paint_elf_size > 0)
        vfs_create_file("/bin/paint.elf", embedded_paint_elf, (size_t)embedded_paint_elf_size);
    if (embedded_browser_elf_size > 0)
        vfs_create_file("/bin/browser.elf", embedded_browser_elf, (size_t)embedded_browser_elf_size);
    if (embedded_viewer_elf_size > 0)
        vfs_create_file("/bin/viewer.elf", embedded_viewer_elf, (size_t)embedded_viewer_elf_size);
    if (embedded_ray3d_elf_size > 0)
        vfs_create_file("/bin/ray3d.elf", embedded_ray3d_elf, (size_t)embedded_ray3d_elf_size);
    if (embedded_studio_elf_size > 0)
        vfs_create_file("/bin/studio.elf", embedded_studio_elf, (size_t)embedded_studio_elf_size);

    /* Create a real demo PCM WAV file (/home/melody.wav: 11025 Hz, 8-bit mono, 2.0s) */
    {
        uint32_t rate = 11025u;
        uint32_t n_samples = 22050u;
        uint32_t tot = 44u + n_samples;
        uint8_t *wav = (uint8_t *)kmalloc(tot);
        if (wav) {
            static const uint16_t notes[8] = { 262, 330, 392, 523, 392, 330, 294, 392 };
            kmemcpy(wav + 0, "RIFF", 4);
            uint32_t riff_sz = tot - 8u; kmemcpy(wav + 4, &riff_sz, 4);
            kmemcpy(wav + 8, "WAVEfmt ", 8);
            uint32_t fmt_sz = 16u; uint16_t pcm = 1u, ch = 1u, bps = 8u, ba = 1u;
            uint32_t br = rate;
            kmemcpy(wav + 16, &fmt_sz, 4); kmemcpy(wav + 20, &pcm, 2); kmemcpy(wav + 22, &ch, 2);
            kmemcpy(wav + 24, &rate, 4);   kmemcpy(wav + 28, &br, 4);  kmemcpy(wav + 32, &ba, 2);
            kmemcpy(wav + 34, &bps, 2);
            kmemcpy(wav + 36, "data", 4);
            kmemcpy(wav + 40, &n_samples, 4);
            for (uint32_t i = 0; i < n_samples; ++i) {
                uint32_t ni = (i / (n_samples / 8u)) % 8u;
                uint32_t per = rate / notes[ni];
                uint32_t ph = i % per;
                wav[44u + i] = (ph < per / 2u) ? 176u : 80u;
            }
            vfs_create_file("/home/melody.wav", wav, tot);
            kfree(wav);
        }
    }

    /* Generate a real zlib/DEFLATE PNG artwork (/home/badge.png) */
    {
        size_t psz = 0;
        uint8_t *png = png_make_sample(&psz);
        if (png && psz > 0) {
            vfs_create_file("/home/badge.png", png, psz);
            kfree(png);
        }
    }
}
