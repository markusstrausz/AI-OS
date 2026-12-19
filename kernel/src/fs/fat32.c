#include "fs/fat32.h"
#include "drivers/ahci.h"
#include "drivers/nvme.h"
#include "drivers/xhci.h"
#include "drivers/serial.h"

static int blk_ready(void) { return ahci_is_ready() || nvme_is_ready() || xhci_msc_is_ready(); }
static uint64_t blk_sectors(void) {
    if (ahci_is_ready()) return ahci_sector_count();
    if (nvme_is_ready()) return nvme_sector_count();
    return xhci_msc_sector_count();
}
static int blk_read(uint64_t lba, uint32_t cnt, void *buf) {
    if (ahci_is_ready()) return ahci_read_sectors(lba, cnt, buf);
    if (nvme_is_ready()) return nvme_read_sectors(lba, cnt, buf);
    return xhci_msc_read_sectors(lba, cnt, buf);
}
static int blk_write(uint64_t lba, uint32_t cnt, const void *buf) {
    if (ahci_is_ready()) return ahci_write_sectors(lba, cnt, buf);
    if (nvme_is_ready()) return nvme_write_sectors(lba, cnt, buf);
    return xhci_msc_write_sectors(lba, cnt, buf);
}
#include "lib/kstring.h"
#include "lib/sync.h"
#include "mm/heap.h"

#define FAT32_EOC       0x0FFFFFF8u
#define FAT32_EOC_MARK  0x0FFFFFFFu
#define FAT32_MASK      0x0FFFFFFFu

#define ATTR_READ_ONLY  0x01
#define ATTR_HIDDEN     0x02
#define ATTR_SYSTEM     0x04
#define ATTR_VOLUME_ID  0x08
#define ATTR_DIR        0x10
#define ATTR_ARCHIVE    0x20
#define ATTR_LFN        0x0F

typedef struct __attribute__((packed)) {
    uint8_t  boot_ind;
    uint8_t  chs_start[3];
    uint8_t  part_type;
    uint8_t  chs_end[3];
    uint32_t start_lba;
    uint32_t sector_count;
} MbrPartEntry;

typedef struct __attribute__((packed)) {
    uint64_t signature;
    uint32_t revision;
    uint32_t header_size;
    uint32_t header_crc32;
    uint32_t reserved;
    uint64_t current_lba;
    uint64_t backup_lba;
    uint64_t first_usable_lba;
    uint64_t last_usable_lba;
    uint8_t  disk_guid[16];
    uint64_t part_entry_lba;
    uint32_t num_part_entries;
    uint32_t part_entry_size;
    uint32_t part_array_crc32;
} GptHeader;

typedef struct __attribute__((packed)) {
    uint8_t  type_guid[16];
    uint8_t  uniq_guid[16];
    uint64_t first_lba;
    uint64_t last_lba;
    uint64_t attrs;
    uint16_t name_utf16[36];
} GptPartEntry;

typedef struct __attribute__((packed)) {
    uint8_t  jmp[3];
    char     oem[8];
    uint16_t bytes_per_sector;
    uint8_t  sectors_per_cluster;
    uint16_t reserved_sectors;
    uint8_t  num_fats;
    uint16_t root_entry_count;
    uint16_t total_sectors_16;
    uint8_t  media;
    uint16_t fat_size_16;
    uint16_t sectors_per_track;
    uint16_t num_heads;
    uint32_t hidden_sectors;
    uint32_t total_sectors_32;
    uint32_t fat_size_32;
    uint16_t ext_flags;
    uint16_t fs_version;
    uint32_t root_cluster;
    uint16_t fs_info_sector;
    uint16_t backup_boot_sector;
    uint8_t  reserved[12];
    uint8_t  drive_num;
    uint8_t  reserved1;
    uint8_t  boot_sig;
    uint32_t volume_id;
    char     volume_label[11];
    char     fs_type[8];
} Fat32Bpb;

typedef struct __attribute__((packed)) {
    char     name[11];
    uint8_t  attr;
    uint8_t  ntres;
    uint8_t  crt_time_tenth;
    uint16_t crt_time;
    uint16_t crt_date;
    uint16_t lst_acc_date;
    uint16_t fst_clus_hi;
    uint16_t wrt_time;
    uint16_t wrt_date;
    uint16_t fst_clus_lo;
    uint32_t file_size;
} FatDirEnt;

typedef struct __attribute__((packed)) {
    uint8_t  ord;
    uint16_t name1[5];
    uint8_t  attr;
    uint8_t  type;
    uint8_t  chksum;
    uint16_t name2[6];
    uint16_t fst_clus_lo;
    uint16_t name3[2];
} FatLfnEnt;

typedef struct {
    int      mounted;
    char     part_kind[8];
    char     label[12];
    uint64_t part_lba;
    uint64_t part_sectors;
    uint32_t spc;
    uint32_t reserved_sectors;
    uint32_t num_fats;
    uint32_t fat_sectors;
    uint32_t root_cluster;
    uint32_t fs_info_sector;
    uint64_t fat_start_lba;
    uint64_t data_start_lba;
    uint32_t total_clusters;
    uint32_t alloc_hint;
} Fat32Vol;

static Fat32Vol g_vol;
static Spinlock g_fat_lock = {0};

#define SEC_CACHE_SZ 16
typedef struct {
    int      valid;
    uint64_t lba;
    uint32_t age;
    uint8_t  data[512];
} SecCacheEnt;
static SecCacheEnt g_sec_cache[SEC_CACHE_SZ];
static uint32_t g_sec_age = 1;

static int ascii_icmp(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = *a++;
        char cb = *b++;
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb) return (int)(unsigned char)ca - (int)(unsigned char)cb;
    }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

static uint64_t cluster_to_lba(uint32_t cluster)
{
    return g_vol.data_start_lba + (uint64_t)(cluster - 2u) * g_vol.spc;
}

static int read_sec(uint64_t lba, void *buf)
{
    for (int i = 0; i < SEC_CACHE_SZ; ++i) {
        if (g_sec_cache[i].valid && g_sec_cache[i].lba == lba) {
            g_sec_cache[i].age = g_sec_age++;
            kmemcpy(buf, g_sec_cache[i].data, 512);
            return 0;
        }
    }
    if (blk_read(lba, 1, buf) != 0)
        return -1;
    int vic = 0;
    for (int i = 0; i < SEC_CACHE_SZ; ++i) {
        if (!g_sec_cache[i].valid) { vic = i; break; }
        if (g_sec_cache[i].age < g_sec_cache[vic].age) vic = i;
    }
    g_sec_cache[vic].valid = 1;
    g_sec_cache[vic].lba   = lba;
    g_sec_cache[vic].age   = g_sec_age++;
    kmemcpy(g_sec_cache[vic].data, buf, 512);
    return 0;
}

static int write_sec(uint64_t lba, const void *buf)
{
    if (blk_write(lba, 1, buf) != 0)
        return -1;
    for (int i = 0; i < SEC_CACHE_SZ; ++i) {
        if (g_sec_cache[i].valid && g_sec_cache[i].lba == lba) {
            kmemcpy(g_sec_cache[i].data, buf, 512);
            g_sec_cache[i].age = g_sec_age++;
            return 0;
        }
    }
    return 0;
}

static int read_cluster(uint32_t cluster, uint8_t *buf)
{
    if (cluster < 2 || cluster >= g_vol.total_clusters + 2)
        return -1;
    uint64_t lba = cluster_to_lba(cluster);
    uint32_t rem = g_vol.spc;
    uint32_t off = 0;
    while (rem > 0) {
        uint32_t chunk = (rem > 128) ? 128 : rem;
        if (blk_read(lba + off, chunk, buf + off * 512u) != 0) {
            serial_printf("[FAT32] read_cluster(%u) failed at lba=%llu\n",
                          cluster, (unsigned long long)(lba + off));
            return -1;
        }
        off += chunk;
        rem -= chunk;
    }
    return 0;
}

static int write_cluster(uint32_t cluster, const uint8_t *buf)
{
    if (cluster < 2 || cluster >= g_vol.total_clusters + 2)
        return -1;
    uint64_t lba = cluster_to_lba(cluster);
    uint32_t rem = g_vol.spc;
    uint32_t off = 0;
    while (rem > 0) {
        uint32_t chunk = (rem > 128) ? 128 : rem;
        if (blk_write(lba + off, chunk, buf + off * 512u) != 0) {
            serial_printf("[FAT32] write_cluster(%u) failed at lba=%llu\n",
                          cluster, (unsigned long long)(lba + off));
            return -1;
        }
        off += chunk;
        rem -= chunk;
    }
    return 0;
}

static uint32_t fat_get(uint32_t cluster)
{
    if (cluster < 2 || cluster >= g_vol.total_clusters + 2)
        return FAT32_EOC_MARK;
    uint64_t byte_off = (uint64_t)cluster * 4ULL;
    uint64_t sec_lba  = g_vol.fat_start_lba + (byte_off / 512ULL);
    uint32_t sec_off  = (uint32_t)(byte_off % 512ULL);
    uint8_t sec[512];
    if (read_sec(sec_lba, sec) != 0)
        return FAT32_EOC_MARK;
    uint32_t val;
    kmemcpy(&val, sec + sec_off, 4);
    return val & FAT32_MASK;
}

static int fat_set(uint32_t cluster, uint32_t val)
{
    if (cluster < 2 || cluster >= g_vol.total_clusters + 2)
        return -1;
    uint64_t byte_off = (uint64_t)cluster * 4ULL;
    uint64_t sec_idx  = byte_off / 512ULL;
    uint32_t sec_off  = (uint32_t)(byte_off % 512ULL);

    for (uint32_t f = 0; f < g_vol.num_fats; ++f) {
        uint64_t lba = g_vol.fat_start_lba + (uint64_t)f * g_vol.fat_sectors + sec_idx;
        uint8_t sec[512];
        if (read_sec(lba, sec) != 0)
            return -1;
        uint32_t cur;
        kmemcpy(&cur, sec + sec_off, 4);
        uint32_t next = (cur & 0xF0000000u) | (val & FAT32_MASK);
        kmemcpy(sec + sec_off, &next, 4);
        if (write_sec(lba, sec) != 0)
            return -1;
    }
    return 0;
}

static uint32_t fat_alloc_cluster(uint32_t prev_cluster)
{
    uint32_t max_c = g_vol.total_clusters + 2u;
    uint32_t start = (g_vol.alloc_hint >= 2u && g_vol.alloc_hint < max_c) ? g_vol.alloc_hint : 2u;

    uint8_t sec[512];
    uint64_t cached_sec = (uint64_t)-1;

    for (int pass = 0; pass < 2; ++pass) {
        uint32_t lo = (pass == 0) ? start : 2u;
        uint32_t hi = (pass == 0) ? max_c : start;
        for (uint32_t c = lo; c < hi; ++c) {
            uint64_t byte_off = (uint64_t)c * 4ULL;
            uint64_t lba = g_vol.fat_start_lba + (byte_off / 512ULL);
            uint32_t off = (uint32_t)(byte_off % 512ULL);
            if (lba != cached_sec) {
                if (read_sec(lba, sec) != 0)
                    return 0;
                cached_sec = lba;
            }
            uint32_t v;
            kmemcpy(&v, sec + off, 4);
            if ((v & FAT32_MASK) == 0) {
                if (fat_set(c, FAT32_EOC_MARK) != 0)
                    return 0;
                if (prev_cluster >= 2) {
                    if (fat_set(prev_cluster, c) != 0) {
                        serial_printf("[FAT32] fat_alloc_cluster: link %u->%u failed, rolling back\n",
                                      prev_cluster, c);
                        (void)fat_set(c, 0);
                        return 0;
                    }
                }
                g_vol.alloc_hint = c + 1;
                /* Zero out newly allocated cluster */
                size_t cl_sz = (size_t)g_vol.spc * 512u;
                uint8_t *z = (uint8_t *)kcalloc(1, cl_sz);
                if (z) {
                    write_cluster(c, z);
                    kfree(z);
                }
                return c;
            }
        }
    }
    return 0;
}

static void fat_free_chain(uint32_t first_cluster)
{
    uint32_t c = first_cluster;
    uint32_t guard = 0;
    while (c >= 2 && c < FAT32_EOC && guard < g_vol.total_clusters + 4) {
        uint32_t next = fat_get(c);
        fat_set(c, 0);
        if (c < g_vol.alloc_hint)
            g_vol.alloc_hint = c;
        if (next == c) {
            serial_printf("[FAT32] WARN self-loop detected in chain at cluster %u\n", c);
            break;
        }
        c = next;
        ++guard;
    }
}

static uint8_t lfn_checksum(const char short11[11])
{
    uint8_t s = 0;
    for (int i = 0; i < 11; ++i)
        s = (uint8_t)(((s & 1u) << 7) + (s >> 1) + (uint8_t)short11[i]);
    return s;
}

static void decode_83_name(const char short11[11], char *out, size_t cap)
{
    size_t pos = 0;
    int last_base = 7;
    while (last_base >= 0 && short11[last_base] == ' ') --last_base;
    for (int i = 0; i <= last_base && pos + 1 < cap; ++i) {
        char ch = short11[i];
        if (ch >= 'A' && ch <= 'Z') ch += 32;
        out[pos++] = ch;
    }
    int last_ext = 10;
    while (last_ext >= 8 && short11[last_ext] == ' ') --last_ext;
    if (last_ext >= 8 && pos + 1 < cap) {
        out[pos++] = '.';
        for (int i = 8; i <= last_ext && pos + 1 < cap; ++i) {
            char ch = short11[i];
            if (ch >= 'A' && ch <= 'Z') ch += 32;
            out[pos++] = ch;
        }
    }
    out[pos] = '\0';
}

static void append_lfn_part(const FatLfnEnt *lfn, char *lfn_buf)
{
    int seq = lfn->ord & 0x1F;
    if (seq < 1 || seq > 20)
        return;
    int base = (seq - 1) * 13;
    uint16_t chars[13];
    for (int i = 0; i < 5; ++i)  chars[i]      = lfn->name1[i];
    for (int i = 0; i < 6; ++i)  chars[5 + i]  = lfn->name2[i];
    for (int i = 0; i < 2; ++i)  chars[11 + i] = lfn->name3[i];
    for (int i = 0; i < 13; ++i) {
        int idx = base + i;
        if (idx >= FAT32_MAX_NAME - 1) break;
        uint16_t uc = chars[i];
        if (uc == 0x0000 || uc == 0xFFFF) {
            if (uc == 0x0000) lfn_buf[idx] = '\0';
            break;
        }
        lfn_buf[idx] = (uc < 128) ? (char)uc : '?';
    }
}

typedef struct {
    uint32_t dir_cluster;
    uint32_t entry_cluster;
    uint32_t entry_idx;   /* Index within cluster (0..(cl_sz/32)-1) */
    FatDirEnt raw;
    char     name[FAT32_MAX_NAME];
} FoundDirEnt;

static int find_in_dir(uint32_t dir_cluster, const char *target_name,
                       Fat32DirItem *list_out, int max_list, int *list_count_out,
                       FoundDirEnt *found_out)
{
    size_t cl_sz = (size_t)g_vol.spc * 512u;
    uint8_t *cl_buf = (uint8_t *)kmalloc(cl_sz);
    if (!cl_buf) return -1;

    char lfn_buf[FAT32_MAX_NAME];
    uint8_t lfn_chk = 0;
    int lfn_valid = 0;
    kmemset(lfn_buf, 0, sizeof(lfn_buf));

    int list_cnt = 0;
    uint32_t c = dir_cluster;
    uint32_t guard = 0;

    while (c >= 2 && c < FAT32_EOC && guard < 4096) {
        if (read_cluster(c, cl_buf) != 0) {
            kfree(cl_buf);
            return -1;
        }
        uint32_t n_ents = (uint32_t)(cl_sz / sizeof(FatDirEnt));
        const FatDirEnt *ents = (const FatDirEnt *)cl_buf;

        for (uint32_t i = 0; i < n_ents; ++i) {
            const FatDirEnt *e = &ents[i];
            uint8_t first_b = (uint8_t)e->name[0];
            if (first_b == 0x00) {
                if (list_count_out) *list_count_out = list_cnt;
                kfree(cl_buf);
                return found_out ? -1 : 0;
            }
            if (first_b == 0xE5) {
                lfn_valid = 0;
                continue;
            }
            if (e->attr == ATTR_LFN) {
                const FatLfnEnt *lfn = (const FatLfnEnt *)e;
                if (lfn->ord & 0x40) {
                    kmemset(lfn_buf, 0, sizeof(lfn_buf));
                    lfn_chk = lfn->chksum;
                    lfn_valid = 1;
                } else if (lfn_valid && lfn->chksum != lfn_chk) {
                    lfn_valid = 0;
                }
                if (lfn_valid)
                    append_lfn_part(lfn, lfn_buf);
                continue;
            }
            if (e->attr & ATTR_VOLUME_ID) {
                lfn_valid = 0;
                continue;
            }

            char name[FAT32_MAX_NAME];
            if (lfn_valid && lfn_chk == lfn_checksum(e->name) && lfn_buf[0] != '\0') {
                kstrncpy(name, lfn_buf, sizeof(name));
            } else {
                decode_83_name(e->name, name, sizeof(name));
            }
            lfn_valid = 0;

            if (kstrcmp(name, ".") == 0 || kstrcmp(name, "..") == 0)
                continue;

            uint32_t clus = ((uint32_t)e->fst_clus_hi << 16) | e->fst_clus_lo;
            if (list_out && list_cnt < max_list) {
                kstrncpy(list_out[list_cnt].name, name, FAT32_MAX_NAME);
                list_out[list_cnt].is_dir = (e->attr & ATTR_DIR) ? 1 : 0;
                list_out[list_cnt].size = e->file_size;
                list_out[list_cnt].first_cluster = clus;
                ++list_cnt;
            }
            if (target_name && found_out && ascii_icmp(name, target_name) == 0) {
                found_out->dir_cluster = dir_cluster;
                found_out->entry_cluster = c;
                found_out->entry_idx = i;
                found_out->raw = *e;
                kstrncpy(found_out->name, name, FAT32_MAX_NAME);
                kfree(cl_buf);
                return 0;
            }
        }
        uint32_t next = fat_get(c);
        if (next == c) {
            serial_printf("[FAT32] WARN directory cluster loop at cluster %u\n", c);
            break;
        }
        c = next;
        ++guard;
    }

    if (list_count_out) *list_count_out = list_cnt;
    kfree(cl_buf);
    return found_out ? -1 : 0;
}

static int resolve_parent(const char *rel_path, uint32_t *parent_clus_out, char *leaf_out)
{
    if (!g_vol.mounted || !rel_path)
        return -1;
    while (*rel_path == '/') ++rel_path;
    if (*rel_path == '\0')
        return -1;

    char copy[256];
    kstrncpy(copy, rel_path, sizeof(copy));
    size_t len = kstrlen(copy);
    while (len > 0 && copy[len - 1] == '/') copy[--len] = '\0';
    if (len == 0) return -1;

    char *last_slash = 0;
    for (size_t i = 0; i < len; ++i) {
        if (copy[i] == '/') last_slash = &copy[i];
    }

    uint32_t cur = g_vol.root_cluster;
    const char *leaf = copy;
    if (last_slash) {
        *last_slash = '\0';
        leaf = last_slash + 1;
        if (*leaf == '\0') return -1;

        char *p = copy;
        while (*p) {
            while (*p == '/') ++p;
            if (!*p) break;
            char *next = p;
            while (*next && *next != '/') ++next;
            if (*next) *next++ = '\0';

            FoundDirEnt ent;
            if (find_in_dir(cur, p, 0, 0, 0, &ent) != 0)
                return -1;
            if (!(ent.raw.attr & ATTR_DIR))
                return -1;
            cur = ((uint32_t)ent.raw.fst_clus_hi << 16) | ent.raw.fst_clus_lo;
            if (cur < 2) cur = g_vol.root_cluster;
            p = next;
        }
    }

    *parent_clus_out = cur;
    kstrncpy(leaf_out, leaf, FAT32_MAX_NAME);
    return 0;
}

static int resolve_path(const char *rel_path, FoundDirEnt *ent_out, int *is_root_out)
{
    if (!g_vol.mounted || !rel_path)
        return -1;
    while (*rel_path == '/') ++rel_path;
    if (*rel_path == '\0') {
        if (is_root_out) *is_root_out = 1;
        return 0;
    }
    if (is_root_out) *is_root_out = 0;

    uint32_t parent_clus = 0;
    char leaf[FAT32_MAX_NAME];
    if (resolve_parent(rel_path, &parent_clus, leaf) != 0)
        return -1;
    return find_in_dir(parent_clus, leaf, 0, 0, 0, ent_out);
}

static int is_valid_83_char(char c)
{
    if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) return 1;
    if (c == '_' || c == '-' || c == '$' || c == '~') return 1;
    return 0;
}

static void make_short_83(uint32_t dir_cluster, const char *name, char short11[11], int *needs_lfn)
{
    char base[128], ext[32];
    base[0] = '\0';
    ext[0] = '\0';

    const char *dot = 0;
    for (const char *p = name; *p; ++p) {
        if (*p == '.') dot = p;
    }
    size_t blen = dot ? (size_t)(dot - name) : kstrlen(name);
    if (blen >= sizeof(base)) blen = sizeof(base) - 1;
    kmemcpy(base, name, blen);
    base[blen] = '\0';
    if (dot) kstrncpy(ext, dot + 1, sizeof(ext));

    int simple = (blen >= 1 && blen <= 8 && kstrlen(ext) <= 3);
    char b8[8], e3[3];
    kmemset(b8, ' ', 8);
    kmemset(e3, ' ', 3);

    int bi = 0;
    for (size_t i = 0; i < blen; ++i) {
        char c = base[i];
        if (c >= 'a' && c <= 'z') { c -= 32; }
        if (!is_valid_83_char(c)) { c = '_'; simple = 0; }
        if (bi < 8) b8[bi++] = c;
        else simple = 0;
    }
    int ei = 0;
    for (size_t i = 0; ext[i]; ++i) {
        char c = ext[i];
        if (c >= 'a' && c <= 'z') { c -= 32; }
        if (!is_valid_83_char(c)) { c = '_'; simple = 0; }
        if (ei < 3) e3[ei++] = c;
        else simple = 0;
    }
    for (const char *p = name; *p; ++p) {
        if (*p >= 'a' && *p <= 'z') { simple = 0; break; }
    }

    *needs_lfn = !simple;
    if (simple) {
        kmemcpy(short11, b8, 8);
        kmemcpy(short11 + 8, e3, 3);
        return;
    }

    /* Check collisions for ~N suffix */
    Fat32DirItem existing[64];
    int ecnt = 0;
    find_in_dir(dir_cluster, 0, existing, 64, &ecnt, 0);

    for (int idx = 1; idx < 999; ++idx) {
        char cand[11];
        kmemcpy(cand, b8, 8);
        kmemcpy(cand + 8, e3, 3);
        char sfx[8];
        ksnprintf(sfx, sizeof(sfx), "~%d", idx);
        int slen = (int)kstrlen(sfx);
        int pos = (bi < 8 - slen) ? bi : (8 - slen);
        if (pos < 1) pos = 1;
        for (int k = 0; k < slen && pos + k < 8; ++k)
            cand[pos + k] = sfx[k];

        char dec[FAT32_MAX_NAME];
        decode_83_name(cand, dec, sizeof(dec));
        int clash = 0;
        for (int k = 0; k < ecnt; ++k) {
            if (ascii_icmp(existing[k].name, dec) == 0) {
                clash = 1;
                break;
            }
        }
        if (!clash) {
            kmemcpy(short11, cand, 11);
            return;
        }
    }
    kmemcpy(short11, b8, 8);
    kmemcpy(short11 + 8, e3, 3);
}

static int insert_dir_entry(uint32_t dir_cluster, const char *name, uint8_t attr,
                            uint32_t first_cluster, uint32_t size)
{
    char short11[11];
    int needs_lfn = 0;
    make_short_83(dir_cluster, name, short11, &needs_lfn);

    int name_len = (int)kstrlen(name);
    int n_lfn = needs_lfn ? ((name_len + 12) / 13) : 0;
    int needed_slots = n_lfn + 1;

    size_t cl_sz = (size_t)g_vol.spc * 512u;
    uint8_t *cl_buf = (uint8_t *)kmalloc(cl_sz);
    if (!cl_buf) return -1;

    /* Find contiguous free slots (0x00 or 0xE5) across directory cluster chain */
    uint32_t c = dir_cluster;
    uint32_t prev_c = 0;
    int run = 0;
    uint32_t start_c = 0;
    uint32_t start_idx = 0;
    int found_slot = 0;

    for (uint32_t guard = 0; guard < 2048; ++guard) {
        if (c < 2 || c >= FAT32_EOC) {
            c = fat_alloc_cluster(prev_c);
            if (!c) {
                kfree(cl_buf);
                return -1;
            }
        }
        if (read_cluster(c, cl_buf) != 0) {
            kfree(cl_buf);
            return -1;
        }
        uint32_t n_ents = (uint32_t)(cl_sz / sizeof(FatDirEnt));
        const FatDirEnt *ents = (const FatDirEnt *)cl_buf;

        for (uint32_t i = 0; i < n_ents; ++i) {
            uint8_t fb = (uint8_t)ents[i].name[0];
            if (fb == 0x00 || fb == 0xE5) {
                if (run == 0) {
                    start_c = c;
                    start_idx = i;
                }
                ++run;
                if (run >= needed_slots) {
                    found_slot = 1;
                    break;
                }
            } else {
                run = 0;
            }
        }
        if (found_slot) break;
        /* Only support contiguous run within one cluster or across consecutive cluster */
        run = 0;
        prev_c = c;
        c = fat_get(c);
    }

    if (!found_slot) {
        kfree(cl_buf);
        return -1;
    }

    if (read_cluster(start_c, cl_buf) != 0) {
        kfree(cl_buf);
        return -1;
    }
    FatDirEnt *ents = (FatDirEnt *)cl_buf;
    uint8_t chk = lfn_checksum(short11);

    for (int seq = n_lfn; seq >= 1; --seq) {
        FatLfnEnt *lfn = (FatLfnEnt *)&ents[start_idx + (uint32_t)(n_lfn - seq)];
        kmemset(lfn, 0, sizeof(*lfn));
        lfn->ord = (uint8_t)seq | (uint8_t)((seq == n_lfn) ? 0x40 : 0);
        lfn->attr = ATTR_LFN;
        lfn->chksum = chk;
        int base = (seq - 1) * 13;
        uint16_t chars[13];
        for (int k = 0; k < 13; ++k) {
            int pos = base + k;
            if (pos < name_len) chars[k] = (uint8_t)name[pos];
            else if (pos == name_len) chars[k] = 0x0000;
            else chars[k] = 0xFFFF;
        }
        for (int k = 0; k < 5; ++k)  lfn->name1[k] = chars[k];
        for (int k = 0; k < 6; ++k)  lfn->name2[k] = chars[5 + k];
        for (int k = 0; k < 2; ++k)  lfn->name3[k] = chars[11 + k];
    }

    FatDirEnt *de = &ents[start_idx + (uint32_t)n_lfn];
    kmemset(de, 0, sizeof(*de));
    kmemcpy(de->name, short11, 11);
    de->attr = attr;
    de->fst_clus_hi = (uint16_t)(first_cluster >> 16);
    de->fst_clus_lo = (uint16_t)(first_cluster & 0xFFFFu);
    de->file_size = size;

    int rc = write_cluster(start_c, cl_buf);
    kfree(cl_buf);
    return rc;
}

static int try_mount_partition(uint64_t start_lba, uint64_t part_sectors, const char *kind)
{
    uint8_t vbr[512];
    if (read_sec(start_lba, vbr) != 0)
        return -1;
    if (vbr[510] != 0x55 || vbr[511] != 0xAA)
        return -1;

    const Fat32Bpb *bpb = (const Fat32Bpb *)vbr;
    if (bpb->bytes_per_sector != 512 || bpb->sectors_per_cluster == 0 ||
        bpb->num_fats == 0 || bpb->fat_size_32 == 0 || bpb->root_cluster < 2) {
        return -1;
    }
    /* Power of 2 check for sectors_per_cluster */
    if ((bpb->sectors_per_cluster & (bpb->sectors_per_cluster - 1)) != 0)
        return -1;

    uint32_t tot_sec = bpb->total_sectors_32 ? bpb->total_sectors_32 : bpb->total_sectors_16;
    if (part_sectors == 0) part_sectors = tot_sec;
    uint64_t fat_lba = start_lba + bpb->reserved_sectors;
    uint64_t data_lba = fat_lba + (uint64_t)bpb->num_fats * bpb->fat_size_32;
    if (start_lba + tot_sec <= data_lba)
        return -1;

    uint32_t data_secs = (uint32_t)((start_lba + tot_sec) - data_lba);
    uint32_t total_clusters = data_secs / bpb->sectors_per_cluster;
    if (total_clusters < 16)
        return -1;

    kmemset(&g_vol, 0, sizeof(g_vol));
    g_vol.mounted = 1;
    kstrncpy(g_vol.part_kind, kind, sizeof(g_vol.part_kind));
    kmemcpy(g_vol.label, bpb->volume_label, 11);
    g_vol.label[11] = '\0';
    for (int i = 10; i >= 0 && g_vol.label[i] == ' '; --i) g_vol.label[i] = '\0';
    g_vol.part_lba         = start_lba;
    g_vol.part_sectors     = part_sectors;
    g_vol.spc              = bpb->sectors_per_cluster;
    g_vol.reserved_sectors = bpb->reserved_sectors;
    g_vol.num_fats         = bpb->num_fats;
    g_vol.fat_sectors      = bpb->fat_size_32;
    g_vol.root_cluster     = bpb->root_cluster;
    g_vol.fs_info_sector   = bpb->fs_info_sector;
    g_vol.fat_start_lba    = fat_lba;
    g_vol.data_start_lba   = data_lba;
    g_vol.total_clusters   = total_clusters;
    g_vol.alloc_hint       = 3;

    serial_printf("[FAT32] Mounted %s partition at LBA %llu (%llu MiB, spc=%u, clusters=%u, label='%s')\n",
                  g_vol.part_kind,
                  (unsigned long long)g_vol.part_lba,
                  (unsigned long long)((g_vol.part_sectors * 512ULL) / (1024ULL * 1024ULL)),
                  g_vol.spc,
                  g_vol.total_clusters,
                  g_vol.label);
    return 0;
}

int fat32_mount(void)
{
    kmemset(&g_vol, 0, sizeof(g_vol));
    if (!blk_ready() || blk_sectors() < 2048)
        return -1;

    uint8_t sec0[512];
    if (read_sec(0, sec0) != 0)
        return -1;

    if (sec0[510] == 0x55 && sec0[511] == 0xAA) {
        const MbrPartEntry *parts = (const MbrPartEntry *)(sec0 + 446);

        /* 1. Check for GPT Protective MBR (type 0xEE) */
        for (int i = 0; i < 4; ++i) {
            if (parts[i].part_type == 0xEE) {
                uint8_t gpt_hdr_sec[512];
                if (read_sec(1, gpt_hdr_sec) == 0) {
                    const GptHeader *gh = (const GptHeader *)gpt_hdr_sec;
                    if (gh->signature == 0x5452415020494645ULL &&
                        gh->part_entry_size >= 128 &&
                        gh->num_part_entries > 0) {
                        uint32_t max_check = gh->num_part_entries;
                        if (max_check > 32) max_check = 32;
                        uint32_t ents_per_sec = 512u / gh->part_entry_size;
                        uint8_t ent_sec[512];
                        for (uint32_t p = 0; p < max_check; ++p) {
                            uint64_t lba = gh->part_entry_lba + (p / ents_per_sec);
                            if (read_sec(lba, ent_sec) != 0) break;
                            const GptPartEntry *ge = (const GptPartEntry *)(ent_sec + (p % ents_per_sec) * gh->part_entry_size);
                            if (ge->first_lba > 0 && ge->last_lba > ge->first_lba) {
                                if (try_mount_partition(ge->first_lba, ge->last_lba - ge->first_lba + 1, "GPT") == 0)
                                    return 0;
                            }
                        }
                    }
                }
            }
        }

        /* 2. Check standard MBR partitions (prefer 0x0B / 0x0C FAT32) */
        for (int pass = 0; pass < 2; ++pass) {
            for (int i = 0; i < 4; ++i) {
                if (parts[i].part_type == 0 || parts[i].part_type == 0xEE || parts[i].sector_count == 0)
                    continue;
                int is_fat32_type = (parts[i].part_type == 0x0B || parts[i].part_type == 0x0C);
                if (pass == 0 && !is_fat32_type) continue;
                if (try_mount_partition(parts[i].start_lba, parts[i].sector_count, "MBR") == 0)
                    return 0;
            }
        }

        /* 3. Superfloppy VBR at LBA 0 */
        if (try_mount_partition(0, blk_sectors(), "RAW") == 0)
            return 0;
    }

    serial_puts("[FAT32] No FAT32 partition found on AHCI SATA disk\n");
    return -1;
}

int fat32_is_mounted(void)
{
    return g_vol.mounted;
}

int fat32_format_disk(const char *label)
{
    if (!blk_ready())
        return -1;
    uint64_t disk_secs = blk_sectors();
    if (disk_secs < 70000) {
        serial_puts("[FAT32] Disk too small for FAT32 (<35 MiB)\n");
        return -1;
    }
    uint64_t part_lba = 2048;
    uint64_t part_secs = disk_secs - part_lba;
    if (part_secs > 0xFFFFFFFFULL) part_secs = 0xFFFFFFFFULL;

    /* Choose SPC so cluster count >= 65525 */
    uint32_t spc = (part_secs < 524288ULL) ? 1u : 8u;
    uint32_t reserved = 32u;
    uint32_t num_fats = 2u;
    uint32_t tmp_clusters = (uint32_t)((part_secs - reserved) / spc);
    uint32_t fat_secs = (tmp_clusters * 4u + 511u) / 512u;

    uint64_t f = spinlock_acquire(&g_fat_lock);

    /* 1. Write MBR */
    uint8_t sec[512];
    kmemset(sec, 0, sizeof(sec));
    MbrPartEntry *pe = (MbrPartEntry *)(sec + 446);
    pe->boot_ind = 0x80;
    pe->part_type = 0x0C;
    pe->start_lba = (uint32_t)part_lba;
    pe->sector_count = (uint32_t)part_secs;
    sec[510] = 0x55;
    sec[511] = 0xAA;
    if (write_sec(0, sec) != 0) { spinlock_release(&g_fat_lock, f); return -1; }

    /* 2. Write FAT32 VBR + Backup VBR */
    kmemset(sec, 0, sizeof(sec));
    Fat32Bpb *bpb = (Fat32Bpb *)sec;
    bpb->jmp[0] = 0xEB; bpb->jmp[1] = 0x58; bpb->jmp[2] = 0x90;
    kmemcpy(bpb->oem, "AIOSFAT ", 8);
    bpb->bytes_per_sector = 512;
    bpb->sectors_per_cluster = (uint8_t)spc;
    bpb->reserved_sectors = (uint16_t)reserved;
    bpb->num_fats = (uint8_t)num_fats;
    bpb->media = 0xF8;
    bpb->sectors_per_track = 63;
    bpb->num_heads = 255;
    bpb->hidden_sectors = (uint32_t)part_lba;
    bpb->total_sectors_32 = (uint32_t)part_secs;
    bpb->fat_size_32 = fat_secs;
    bpb->root_cluster = 2;
    bpb->fs_info_sector = 1;
    bpb->backup_boot_sector = 6;
    bpb->drive_num = 0x80;
    bpb->boot_sig = 0x29;
    bpb->volume_id = 0x41494F53u;
    kmemset(bpb->volume_label, ' ', 11);
    if (label && label[0]) {
        for (int i = 0; i < 11 && label[i]; ++i) bpb->volume_label[i] = label[i];
    } else {
        kmemcpy(bpb->volume_label, "AI-OS DISK ", 11);
    }
    kmemcpy(bpb->fs_type, "FAT32   ", 8);
    sec[510] = 0x55;
    sec[511] = 0xAA;
    if (write_sec(part_lba, sec) != 0 || write_sec(part_lba + 6, sec) != 0) {
        spinlock_release(&g_fat_lock, f);
        return -1;
    }

    /* 3. FSInfo */
    kmemset(sec, 0, sizeof(sec));
    uint32_t sig1 = 0x41615252u, sig2 = 0x61417272u, free_c = 0xFFFFFFFFu, nxt = 3u;
    kmemcpy(sec + 0, &sig1, 4);
    kmemcpy(sec + 484, &sig2, 4);
    kmemcpy(sec + 488, &free_c, 4);
    kmemcpy(sec + 492, &nxt, 4);
    sec[510] = 0x55;
    sec[511] = 0xAA;
    write_sec(part_lba + 1, sec);
    write_sec(part_lba + 7, sec);

    /* 4. Zero both FAT tables + root cluster */
    uint8_t *zeros = (uint8_t *)kcalloc(1, 32 * 512);
    if (!zeros) { spinlock_release(&g_fat_lock, f); return -1; }
    uint64_t fat_lba = part_lba + reserved;
    uint32_t total_fat_secs = num_fats * fat_secs + spc;
    for (uint32_t off = 0; off < total_fat_secs; off += 32) {
        uint32_t cnt = (total_fat_secs - off > 32) ? 32 : (total_fat_secs - off);
        if (blk_write(fat_lba + off, cnt, zeros) != 0) {
            kfree(zeros);
            spinlock_release(&g_fat_lock, f);
            return -1;
        }
    }
    kfree(zeros);

    /* Initialize FAT[0..2] on both FATs */
    kmemset(sec, 0, sizeof(sec));
    uint32_t f0 = 0x0FFFFFF8u, f1 = 0x0FFFFFFFu, f2 = 0x0FFFFFFFu;
    kmemcpy(sec + 0, &f0, 4);
    kmemcpy(sec + 4, &f1, 4);
    kmemcpy(sec + 8, &f2, 4);
    write_sec(fat_lba, sec);
    write_sec(fat_lba + fat_secs, sec);

    spinlock_release(&g_fat_lock, f);
    return fat32_mount();
}

int fat32_stat(const char *rel_path, int *is_dir_out, size_t *size_out)
{
    uint64_t f = spinlock_acquire(&g_fat_lock);
    FoundDirEnt ent;
    int is_root = 0;
    if (resolve_path(rel_path, &ent, &is_root) != 0) {
        spinlock_release(&g_fat_lock, f);
        return -1;
    }
    if (is_root) {
        if (is_dir_out) *is_dir_out = 1;
        if (size_out) *size_out = 0;
    } else {
        if (is_dir_out) *is_dir_out = (ent.raw.attr & ATTR_DIR) ? 1 : 0;
        if (size_out) *size_out = ent.raw.file_size;
    }
    spinlock_release(&g_fat_lock, f);
    return 0;
}

int fat32_read_file(const char *rel_path, uint8_t **buf_out, size_t *size_out)
{
    uint64_t f = spinlock_acquire(&g_fat_lock);
    FoundDirEnt ent;
    int is_root = 0;
    if (resolve_path(rel_path, &ent, &is_root) != 0 || is_root || (ent.raw.attr & ATTR_DIR)) {
        spinlock_release(&g_fat_lock, f);
        return -1;
    }

    size_t sz = ent.raw.file_size;
    uint8_t *out = (uint8_t *)kmalloc(sz + 1);
    if (!out) {
        spinlock_release(&g_fat_lock, f);
        return -1;
    }

    size_t cl_sz = (size_t)g_vol.spc * 512u;
    uint8_t *cl_buf = (uint8_t *)kmalloc(cl_sz);
    if (!cl_buf) {
        kfree(out);
        spinlock_release(&g_fat_lock, f);
        return -1;
    }

    uint32_t c = ((uint32_t)ent.raw.fst_clus_hi << 16) | ent.raw.fst_clus_lo;
    size_t done = 0;
    while (done < sz && c >= 2 && c < FAT32_EOC) {
        if (read_cluster(c, cl_buf) != 0) {
            kfree(cl_buf);
            kfree(out);
            spinlock_release(&g_fat_lock, f);
            return -1;
        }
        size_t chunk = (sz - done < cl_sz) ? (sz - done) : cl_sz;
        kmemcpy(out + done, cl_buf, chunk);
        done += chunk;
        c = fat_get(c);
    }
    out[done] = '\0';

    kfree(cl_buf);
    if (buf_out) *buf_out = out;
    else kfree(out);
    if (size_out) *size_out = done;
    spinlock_release(&g_fat_lock, f);
    return 0;
}

int fat32_write_file(const char *rel_path, const void *data, size_t size)
{
    uint64_t f = spinlock_acquire(&g_fat_lock);
    uint32_t parent_clus = 0;
    char leaf[FAT32_MAX_NAME];
    if (resolve_parent(rel_path, &parent_clus, leaf) != 0) {
        spinlock_release(&g_fat_lock, f);
        return -1;
    }

    FoundDirEnt existing;
    int exists = (find_in_dir(parent_clus, leaf, 0, 0, 0, &existing) == 0);
    if (exists && (existing.raw.attr & ATTR_DIR)) {
        spinlock_release(&g_fat_lock, f);
        return -1;
    }

    /* Allocate new cluster chain for data */
    size_t cl_sz = (size_t)g_vol.spc * 512u;
    uint32_t first_clus = 0;
    uint32_t prev_clus = 0;
    if (size > 0 && data) {
        uint8_t *cl_buf = (uint8_t *)kmalloc(cl_sz);
        if (!cl_buf) {
            spinlock_release(&g_fat_lock, f);
            return -1;
        }
        size_t off = 0;
        while (off < size) {
            uint32_t nc = fat_alloc_cluster(prev_clus);
            if (!nc) {
                if (first_clus) fat_free_chain(first_clus);
                kfree(cl_buf);
                spinlock_release(&g_fat_lock, f);
                return -1;
            }
            if (!first_clus) first_clus = nc;
            prev_clus = nc;
            size_t chunk = (size - off < cl_sz) ? (size - off) : cl_sz;
            kmemset(cl_buf, 0, cl_sz);
            kmemcpy(cl_buf, (const uint8_t *)data + off, chunk);
            if (write_cluster(nc, cl_buf) != 0) {
                fat_free_chain(first_clus);
                kfree(cl_buf);
                spinlock_release(&g_fat_lock, f);
                return -1;
            }
            off += chunk;
        }
        kfree(cl_buf);
    }

    if (exists) {
        uint32_t old_clus = ((uint32_t)existing.raw.fst_clus_hi << 16) | existing.raw.fst_clus_lo;
        uint8_t *cl_buf = (uint8_t *)kmalloc(cl_sz);
        if (!cl_buf || read_cluster(existing.entry_cluster, cl_buf) != 0) {
            if (cl_buf) kfree(cl_buf);
            if (first_clus) fat_free_chain(first_clus);
            spinlock_release(&g_fat_lock, f);
            return -1;
        }
        FatDirEnt *de = &((FatDirEnt *)cl_buf)[existing.entry_idx];
        de->fst_clus_hi = (uint16_t)(first_clus >> 16);
        de->fst_clus_lo = (uint16_t)(first_clus & 0xFFFFu);
        de->file_size = (uint32_t)size;
        int rc = write_cluster(existing.entry_cluster, cl_buf);
        kfree(cl_buf);
        if (rc == 0 && old_clus >= 2)
            fat_free_chain(old_clus);
        spinlock_release(&g_fat_lock, f);
        return rc;
    }

    int rc = insert_dir_entry(parent_clus, leaf, ATTR_ARCHIVE, first_clus, (uint32_t)size);
    if (rc != 0 && first_clus)
        fat_free_chain(first_clus);
    spinlock_release(&g_fat_lock, f);
    return rc;
}

int fat32_mkdir(const char *rel_path)
{
    uint64_t f = spinlock_acquire(&g_fat_lock);
    FoundDirEnt existing;
    int is_root = 0;
    if (resolve_path(rel_path, &existing, &is_root) == 0) {
        spinlock_release(&g_fat_lock, f);
        return (is_root || (existing.raw.attr & ATTR_DIR)) ? 0 : -1;
    }

    uint32_t parent_clus = 0;
    char leaf[FAT32_MAX_NAME];
    if (resolve_parent(rel_path, &parent_clus, leaf) != 0) {
        spinlock_release(&g_fat_lock, f);
        return -1;
    }

    uint32_t dir_clus = fat_alloc_cluster(0);
    if (!dir_clus) {
        spinlock_release(&g_fat_lock, f);
        return -1;
    }

    size_t cl_sz = (size_t)g_vol.spc * 512u;
    uint8_t *cl_buf = (uint8_t *)kcalloc(1, cl_sz);
    if (!cl_buf) {
        fat_free_chain(dir_clus);
        spinlock_release(&g_fat_lock, f);
        return -1;
    }
    FatDirEnt *ents = (FatDirEnt *)cl_buf;
    kmemcpy(ents[0].name, ".          ", 11);
    ents[0].attr = ATTR_DIR;
    ents[0].fst_clus_hi = (uint16_t)(dir_clus >> 16);
    ents[0].fst_clus_lo = (uint16_t)(dir_clus & 0xFFFFu);

    uint32_t dotdot = (parent_clus == g_vol.root_cluster) ? 0 : parent_clus;
    kmemcpy(ents[1].name, "..         ", 11);
    ents[1].attr = ATTR_DIR;
    ents[1].fst_clus_hi = (uint16_t)(dotdot >> 16);
    ents[1].fst_clus_lo = (uint16_t)(dotdot & 0xFFFFu);

    int rc = write_cluster(dir_clus, cl_buf);
    kfree(cl_buf);
    if (rc != 0 || insert_dir_entry(parent_clus, leaf, ATTR_DIR, dir_clus, 0) != 0) {
        fat_free_chain(dir_clus);
        spinlock_release(&g_fat_lock, f);
        return -1;
    }
    spinlock_release(&g_fat_lock, f);
    return 0;
}

int fat32_delete(const char *rel_path)
{
    uint64_t f = spinlock_acquire(&g_fat_lock);
    FoundDirEnt ent;
    int is_root = 0;
    if (resolve_path(rel_path, &ent, &is_root) != 0 || is_root) {
        spinlock_release(&g_fat_lock, f);
        return -1;
    }

    uint32_t clus = ((uint32_t)ent.raw.fst_clus_hi << 16) | ent.raw.fst_clus_lo;
    if (ent.raw.attr & ATTR_DIR) {
        Fat32DirItem child;
        int cnt = 0;
        if (find_in_dir(clus, 0, &child, 1, &cnt, 0) != 0 || cnt > 0) {
            spinlock_release(&g_fat_lock, f);
            return -1;
        }
    }

    size_t cl_sz = (size_t)g_vol.spc * 512u;
    uint8_t *cl_buf = (uint8_t *)kmalloc(cl_sz);
    if (!cl_buf || read_cluster(ent.entry_cluster, cl_buf) != 0) {
        if (cl_buf) kfree(cl_buf);
        spinlock_release(&g_fat_lock, f);
        return -1;
    }
    FatDirEnt *ents = (FatDirEnt *)cl_buf;
    uint8_t chk = lfn_checksum(ents[ent.entry_idx].name);
    ents[ent.entry_idx].name[0] = (char)0xE5;
    /* Also mark preceding LFN entries in same cluster as deleted */
    for (int i = (int)ent.entry_idx - 1; i >= 0; --i) {
        if (ents[i].attr == ATTR_LFN && ((const FatLfnEnt *)&ents[i])->chksum == chk) {
            int last = (((const FatLfnEnt *)&ents[i])->ord & 0x40) != 0;
            ents[i].name[0] = (char)0xE5;
            if (last) break;
        } else {
            break;
        }
    }
    int rc = write_cluster(ent.entry_cluster, cl_buf);
    kfree(cl_buf);
    if (rc == 0 && clus >= 2)
        fat_free_chain(clus);
    spinlock_release(&g_fat_lock, f);
    return rc;
}

int fat32_list(const char *rel_dir, Fat32DirItem *out_items, int max_out)
{
    uint64_t f = spinlock_acquire(&g_fat_lock);
    FoundDirEnt ent;
    int is_root = 0;
    if (resolve_path(rel_dir, &ent, &is_root) != 0) {
        spinlock_release(&g_fat_lock, f);
        return -1;
    }
    uint32_t clus = is_root ? g_vol.root_cluster
                            : (((uint32_t)ent.raw.fst_clus_hi << 16) | ent.raw.fst_clus_lo);
    if (!is_root && !(ent.raw.attr & ATTR_DIR)) {
        spinlock_release(&g_fat_lock, f);
        return -1;
    }
    int cnt = 0;
    int rc = find_in_dir(clus, 0, out_items, max_out, &cnt, 0);
    spinlock_release(&g_fat_lock, f);
    return (rc == 0) ? cnt : -1;
}

void fat32_get_info(char *label_out, size_t label_cap,
                    uint64_t *total_kib_out, uint64_t *free_kib_out,
                    const char **part_kind_out, uint64_t *part_lba_out)
{
    if (!g_vol.mounted) {
        if (label_out && label_cap) label_out[0] = '\0';
        if (total_kib_out) *total_kib_out = 0;
        if (free_kib_out) *free_kib_out = 0;
        if (part_kind_out) *part_kind_out = "NONE";
        if (part_lba_out) *part_lba_out = 0;
        return;
    }
    if (label_out && label_cap) kstrncpy(label_out, g_vol.label, label_cap);
    if (total_kib_out) *total_kib_out = ((uint64_t)g_vol.total_clusters * g_vol.spc * 512ULL) / 1024ULL;
    if (free_kib_out) *free_kib_out = 0;
    if (part_kind_out) *part_kind_out = g_vol.part_kind;
    if (part_lba_out) *part_lba_out = g_vol.part_lba;
}
