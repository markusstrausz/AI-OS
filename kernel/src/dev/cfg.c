#include "dev/cfg.h"
#include "fs/fat32.h"
#include "fs/vfs.h"
#include "lib/kstring.h"

#define CFG_PATH "/disk/aios.cfg"

static int parse_u32(const char *s, uint32_t *out)
{
    uint32_t v = 0;
    int any = 0;
    while (*s >= '0' && *s <= '9') {
        v = v * 10u + (uint32_t)(*s - '0');
        any = 1;
        s++;
    }
    if (!any) return -1;
    *out = v;
    return 0;
}

void cfg_load(OsConfig *out)
{
    if (!out) return;
    out->theme_id = 0;
    out->keymap_id = 0;
    out->disp_w = 1280;
    out->disp_h = 800;

    if (!fat32_is_mounted()) return;
    const void *raw = 0;
    size_t sz = 0;
    if (vfs_read_file(CFG_PATH, &raw, &sz) != 0 || !raw || sz == 0) return;

    const char *p = (const char *)raw;
    const char *end = p + sz;
    while (p < end) {
        char line[96];
        size_t n = 0;
        while (p < end && *p != '\n' && *p != '\r') {
            if (n + 1 < sizeof(line)) line[n++] = *p;
            p++;
        }
        line[n] = '\0';
        while (p < end && (*p == '\n' || *p == '\r')) p++;

        if (kstrncmp(line, "theme=", 6) == 0) {
            uint32_t t = 0;
            if (parse_u32(line + 6, &t) == 0 && t < 3u) out->theme_id = (int)t;
        } else if (kstrncmp(line, "keymap=", 7) == 0) {
            if (kstrcmp(line + 7, "DE") == 0 || kstrcmp(line + 7, "1") == 0) out->keymap_id = 1;
            else out->keymap_id = 0;
        } else if (kstrncmp(line, "width=", 6) == 0) {
            uint32_t w = 0;
            if (parse_u32(line + 6, &w) == 0 && w >= 800u && w <= 1920u) out->disp_w = w;
        } else if (kstrncmp(line, "height=", 7) == 0) {
            uint32_t h = 0;
            if (parse_u32(line + 7, &h) == 0 && h >= 600u && h <= 1080u) out->disp_h = h;
        }
    }
}

int cfg_save(const OsConfig *cfg)
{
    if (!cfg || !fat32v_writable(fat32_disk_volume())) return -1;
    char buf[160];
    ksnprintf(buf, sizeof(buf),
              "theme=%d\nkeymap=%s\nwidth=%u\nheight=%u\n",
              cfg->theme_id,
              (cfg->keymap_id == 1) ? "DE" : "US",
              (unsigned)cfg->disp_w,
              (unsigned)cfg->disp_h);
    return vfs_write_file(CFG_PATH, buf, kstrlen(buf));
}
