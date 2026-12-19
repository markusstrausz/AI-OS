#include "gui/apps.h"

#include "dev/cc.h"
#include "dev/clip.h"
#include "dev/crash.h"
#include "drivers/ahci.h"
#include "drivers/fb.h"
#include "drivers/timer.h"
#include "fs/vfs.h"
#include "lib/kstring.h"
#include "lib/png.h"
#include "mm/heap.h"
#include "mm/pmm.h"
#include "net/gemini.h"
#include "net/net.h"
#include "proc/elf.h"

#define TITLEBAR_H 28

#define COL_WIN_BORDER 0x2A3F5F
#define COL_TEXT       0xE2E8F0
#define COL_MUTED      0x94A3B8
#define COL_ACCENT     0x38BDF8
#define COL_GREEN      0x34D399
#define COL_WARN       0xFBBF24
#define COL_RED        0xEF4444
#define COL_PURPLE     0xC084FC
#define COL_BTN_BG     0x1E3A5F
#define COL_BTN_HOVER  0x2563EB

static void (*g_focus_cb)(int win_id) = 0;
static void (*g_term_cb)(const char *msg) = 0;

/* --- IDE state --- */
#define IDE_BUF_CAP 2048
static char g_ide_path[128]    = "/home/hello_dev.c";
static char g_ide_out_elf[128] = "/home/hello_dev.elf";
static char g_ide_src[IDE_BUF_CAP];
static int  g_ide_len = 0;
static char g_ide_status[96] = "Ready (Click Build CC then Run ELF)";
static int  g_ide_status_err = 0;

/* --- Web Browser state (Enhanced) --- */
#define BROWSER_RAW_CAP 32768
#define MAX_BROWSER_LINKS 48
#define MAX_BROWSER_IMGS 16

typedef struct {
    int32_t x, y, w, h;
    char    href[256];
    int     is_active;
} BrowserLink;

typedef struct {
    char    src[256];
    int32_t x, y, w, h;
} BrowserImg;

static char g_url[256] = "file:///ramdisk/welcome.html";
static int  g_url_len = 29;
static char *g_page_raw = 0;
static int  g_page_raw_len = 0;
static char g_page_status[96] = "Local VFS";
static BrowserLink g_links[MAX_BROWSER_LINKS];
static BrowserImg g_imgs[MAX_BROWSER_IMGS];
static int  g_link_count = 0;
static int  g_img_count = 0;
static int  g_scroll_y = 0;
static int32_t g_viewport_h = 0;

/* --- Gemini AI state --- */
static char g_gem_prompt[256] = "Write a C program printing counter 1..5 with print_int";
static int  g_gem_plen = 54;
static char g_gem_reply[2048] = "Ask Gemini anything or click [Gen C App] -> [-> C-IDE] -> [Build CC]!";
static char g_gem_status[64] = "Idle";

static int pt_in(int32_t px, int32_t py, int32_t rx, int32_t ry, int32_t rw, int32_t rh)
{
    return px >= rx && px < (rx + rw) && py >= ry && py < (ry + rh);
}

static void draw_btn(int32_t x, int32_t y, int32_t w, int32_t h,
                     const char *label, uint32_t bg, uint32_t border, uint32_t fg)
{
    fb_fill_rect((uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h, bg);
    fb_draw_rect((uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h, border);
    int32_t tw = (int32_t)kstrlen(label) * 8;
    int32_t tx = x + (w - tw) / 2;
    int32_t ty = y + (h - 16) / 2;
    if (tx < x + 2) tx = x + 2;
    fb_draw_text_scaled((uint32_t)tx, (uint32_t)ty, fg, bg, 1, 1, label);
}

static void derive_elf_path(const char *src_path, char *out, size_t cap)
{
    kstrncpy(out, src_path, cap);
    size_t l = kstrlen(out);
    if (l >= 2 && out[l - 2] == '.' && out[l - 1] == 'c') {
        out[l - 2] = '\0';
    }
    char tmp[128];
    ksnprintf(tmp, sizeof(tmp), "%s.elf", out);
    kstrncpy(out, tmp, cap);
}

void apps_ide_load(const char *path)
{
    if (!path || !path[0]) return;
    kstrncpy(g_ide_path, path, sizeof(g_ide_path));
    derive_elf_path(path, g_ide_out_elf, sizeof(g_ide_out_elf));

    const void *data = 0;
    size_t sz = 0;
    if (vfs_read_file(path, &data, &sz) == 0 && data) {
        size_t cp = (sz >= IDE_BUF_CAP) ? (IDE_BUF_CAP - 1) : sz;
        kmemcpy(g_ide_src, data, cp);
        g_ide_src[cp] = '\0';
        g_ide_len = (int)cp;
        ksnprintf(g_ide_status, sizeof(g_ide_status), "Loaded %s (%d B)", path, g_ide_len);
    } else {
        kstrncpy(g_ide_src, "int main() {\n    print(\"Hello AI-OS!\\n\");\n    return 0;\n}\n", IDE_BUF_CAP);
        g_ide_len = (int)kstrlen(g_ide_src);
        ksnprintf(g_ide_status, sizeof(g_ide_status), "New C file: %s", path);
    }
    g_ide_status_err = 0;
}

void apps_ide_set_code(const char *code)
{
    if (!code) return;
    kstrncpy(g_ide_src, code, IDE_BUF_CAP);
    g_ide_len = (int)kstrlen(g_ide_src);
    g_ide_status_err = 0;
    kstrncpy(g_ide_status, "Updated from Gemini AI (click Build CC!)", sizeof(g_ide_status));
}

void apps_browser_open(const char *url)
{
    if (!url || !url[0]) return;
    kstrncpy(g_url, url, sizeof(g_url));
    g_url_len = (int)kstrlen(g_url);
    g_scroll_y = 0;

    if (!g_page_raw) {
        g_page_raw = (char *)kmalloc(BROWSER_RAW_CAP);
        if (!g_page_raw) return;
    }

    g_link_count = 0;
    g_img_count = 0;
    g_page_raw_len = 0;

    if (kstrncmp(url, "file://", 7) == 0) {
        const char *vpath = url + 7;
        const void *data = 0;
        size_t sz = 0;
        if (vfs_read_file(vpath, &data, &sz) == 0 && data) {
            size_t cp = (sz >= BROWSER_RAW_CAP) ? (BROWSER_RAW_CAP - 1) : sz;
            kmemcpy(g_page_raw, data, cp);
            g_page_raw[cp] = '\0';
            g_page_raw_len = (int)cp;
            ksnprintf(g_page_status, sizeof(g_page_status), "File (%llu B)", (unsigned long long)sz);
        } else {
            ksnprintf(g_page_raw, BROWSER_RAW_CAP,
                      "<h1>404 Not Found</h1><p>File not found: %s</p>"
                      "<p><a href=\"file:///home/welcome.html\">Go to Home</a></p>", vpath);
            g_page_raw_len = (int)kstrlen(g_page_raw);
            kstrncpy(g_page_status, "VFS 404", sizeof(g_page_status));
        }
        return;
    }

    size_t blen = 0;
    int code = net_http_get(url, g_page_raw, BROWSER_RAW_CAP - 1, &blen);
    if (code < 0) {
        ksnprintf(g_page_raw, BROWSER_RAW_CAP,
                  "<h1>Connection Error</h1>"
                  "<p>Failed to load <b>%s</b></p>"
                  "<p>Error code: %d</p>"
                  "<p><a href=\"file:///home/welcome.html\">Back to Home</a></p>",
                  url, code);
        g_page_raw_len = (int)kstrlen(g_page_raw);
        ksnprintf(g_page_status, sizeof(g_page_status), "Error %d", code);
    } else {
        g_page_raw_len = (int)blen;
        g_page_raw[blen] = '\0';
        ksnprintf(g_page_status, sizeof(g_page_status), "HTTP %d (%llu B)", code, (unsigned long long)blen);
    }
}

void apps_gemini_ask_ctx(const char *prompt, const char *code_ctx)
{
    if (prompt && prompt[0]) {
        kstrncpy(g_gem_prompt, prompt, sizeof(g_gem_prompt));
        g_gem_plen = (int)kstrlen(g_gem_prompt);
    }
    int code = gemini_ask(g_gem_prompt, code_ctx, g_gem_reply, sizeof(g_gem_reply));
    if (code >= 100) {
        ksnprintf(g_gem_status, sizeof(g_gem_status), "HTTP %d OK", code);
    } else {
        ksnprintf(g_gem_status, sizeof(g_gem_status), "Bridge Err (%d)", code);
    }
}

void apps_init(void (*focus_cb)(int win_id), void (*term_cb)(const char *msg))
{
    g_focus_cb = focus_cb;
    g_term_cb  = term_cb;
    apps_ide_load("/home/hello_dev.c");
    apps_browser_open("file:///home/welcome.html");
}

/* ==================== C-IDE RENDER & EVENTS ==================== */
static int is_c_kw(const char *w)
{
    static const char *kws[] = {
        "int", "long", "char", "void", "if", "else", "while", "for",
        "return", "break", "continue", "print", "prints", "print_int",
        "sleep_ms", "getpid", "uptime", "exit", "yield"
    };
    for (int i = 0; i < 19; ++i) {
        if (kstrcmp(w, kws[i]) == 0) return 1;
    }
    return 0;
}

static void draw_c_line_hl(int32_t x, int32_t y, const char *line, int max_chars)
{
    int i = 0, col = 0;
    while (line[i] && col < max_chars) {
        if (line[i] == '/' && line[i + 1] == '/') {
            char rest[96];
            int n = 0;
            while (line[i] && col < max_chars && n + 1 < 96) { rest[n++] = line[i++]; col++; }
            rest[n] = '\0';
            fb_draw_text_scaled((uint32_t)x, (uint32_t)y, COL_GREEN, 0, 1, 1, rest);
            break;
        }
        if (line[i] == '"') {
            char s[96]; int n = 0;
            s[n++] = line[i++]; col++;
            while (line[i] && col < max_chars && n + 1 < 96) {
                char c = line[i++]; s[n++] = c; col++;
                if (c == '"' && s[n - 2] != '\\') break;
            }
            s[n] = '\0';
            fb_draw_text_scaled((uint32_t)x, (uint32_t)y, COL_WARN, 0, 1, 1, s);
            x += n * 8;
            continue;
        }
        if ((line[i] >= 'a' && line[i] <= 'z') || (line[i] >= 'A' && line[i] <= 'Z') || line[i] == '_') {
            char id[48]; int n = 0;
            while (((line[i] >= 'a' && line[i] <= 'z') || (line[i] >= 'A' && line[i] <= 'Z') ||
                    (line[i] >= '0' && line[i] <= '9') || line[i] == '_') &&
                   col < max_chars && n + 1 < 48) {
                id[n++] = line[i++]; col++;
            }
            id[n] = '\0';
            uint32_t c = is_c_kw(id) ? COL_PURPLE : COL_TEXT;
            fb_draw_text_scaled((uint32_t)x, (uint32_t)y, c, 0, 1, 1, id);
            x += n * 8;
            continue;
        }
        char ch[2] = { line[i++], '\0' };
        uint32_t c = (ch[0] >= '0' && ch[0] <= '9') ? COL_ACCENT : COL_TEXT;
        fb_draw_text_scaled((uint32_t)x, (uint32_t)y, c, 0, 1, 1, ch);
        x += 8; col++;
    }
}

void apps_draw_ide(int32_t x, int32_t y, int32_t w, int32_t h, int focused, int32_t mx, int32_t my)
{
    int32_t cx = x + 10;
    int32_t cy = y + TITLEBAR_H + 8;
    int32_t cw = w - 20;

    static const char *labels[5] = { "New", "Save+SATA", "Build CC", "Run ELF", "Ask AI" };
    static const int32_t bws[5]  = { 54, 92, 92, 82, 74 };
    int32_t bx = cx;
    for (int i = 0; i < 5; ++i) {
        int hov = pt_in(mx, my, bx, cy, bws[i], 24);
        uint32_t border = (i == 2) ? COL_WARN : (i == 3 ? COL_GREEN : (i == 4 ? COL_PURPLE : COL_ACCENT));
        draw_btn(bx, cy, bws[i], 24, labels[i], hov ? COL_BTN_HOVER : COL_BTN_BG, border, COL_TEXT);
        bx += bws[i] + 8;
    }

    fb_draw_text_scaled((uint32_t)(bx + 6), (uint32_t)(cy + 4), COL_MUTED, 0, 1, 1, g_ide_path);
    cy += 32;

    int32_t ed_h = h - TITLEBAR_H - 76;
    fb_fill_rect((uint32_t)cx, (uint32_t)cy, (uint32_t)cw, (uint32_t)ed_h, 0x09111E);
    fb_draw_rect((uint32_t)cx, (uint32_t)cy, (uint32_t)cw, (uint32_t)ed_h, focused ? COL_ACCENT : COL_WIN_BORDER);
    fb_fill_rect((uint32_t)(cx + 1), (uint32_t)(cy + 1), 32, (uint32_t)(ed_h - 2), 0x0E1A2E);

    int max_rows = (ed_h - 10) / 18;
    int max_cols = (cw - 44) / 8;
    if (max_cols > 80) max_cols = 80;

    int line_no = 1, row = 0, pos = 0;
    while (row < max_rows) {
        char lbuf[96];
        int li = 0;
        while (pos < g_ide_len && g_ide_src[pos] != '\n' && li + 1 < 95) {
            lbuf[li++] = g_ide_src[pos++];
        }
        int hit_nl = (pos < g_ide_len && g_ide_src[pos] == '\n');
        if (hit_nl) pos++;
        if (!hit_nl && pos == g_ide_len && focused && ((timer_ticks() / 40) % 2) == 0 && li + 1 < 95) {
            lbuf[li++] = '_';
        }
        lbuf[li] = '\0';

        char lnum[8];
        ksnprintf(lnum, sizeof(lnum), "%02d", line_no++);
        fb_draw_text_scaled((uint32_t)(cx + 8), (uint32_t)(cy + 6 + row * 18), COL_MUTED, 0, 1, 1, lnum);
        draw_c_line_hl(cx + 38, cy + 6 + row * 18, lbuf, max_cols);
        row++;
        if (pos >= g_ide_len && !hit_nl) break;
    }

    fb_draw_text_scaled((uint32_t)cx, (uint32_t)(y + h - 24),
                        g_ide_status_err ? COL_RED : COL_GREEN, 0, 1, 1, g_ide_status);
}

void apps_click_ide(int32_t x, int32_t y, int32_t w, int32_t h, int32_t mx, int32_t my)
{
    (void)w; (void)h;
    int32_t cx = x + 10;
    int32_t cy = y + TITLEBAR_H + 8;
    static const int32_t bws[5] = { 54, 92, 92, 82, 74 };

    int hit = -1;
    int32_t bx = cx;
    for (int i = 0; i < 5; ++i) {
        if (pt_in(mx, my, bx, cy, bws[i], 24)) { hit = i; break; }
        bx += bws[i] + 8;
    }
    if (hit < 0) return;

    if (hit == 0) { /* New */
        kstrncpy(g_ide_path, "/home/app.c", sizeof(g_ide_path));
        derive_elf_path(g_ide_path, g_ide_out_elf, sizeof(g_ide_out_elf));
        kstrncpy(g_ide_src, "int main() {\n    print(\"Hello from app.c!\\n\");\n    return 0;\n}\n", IDE_BUF_CAP);
        g_ide_len = (int)kstrlen(g_ide_src);
        g_ide_status_err = 0;
        kstrncpy(g_ide_status, "Created /home/app.c", sizeof(g_ide_status));
    } else if (hit == 1) { /* Save+SATA */
        vfs_write_file(g_ide_path, g_ide_src, (size_t)g_ide_len);
        if (ahci_is_ready() && ahci_vfs_sync() == 0)
            ksnprintf(g_ide_status, sizeof(g_ide_status), "Saved %s + SATA (%d B)", g_ide_path, g_ide_len);
        else
            ksnprintf(g_ide_status, sizeof(g_ide_status), "Saved %s in RAM (%d B)", g_ide_path, g_ide_len);
        g_ide_status_err = 0;
    } else if (hit == 2) { /* Build CC */
        vfs_write_file(g_ide_path, g_ide_src, (size_t)g_ide_len);
        char diag[96];
        int rc = cc_compile_source(g_ide_src, g_ide_out_elf, diag, sizeof(diag));
        kstrncpy(g_ide_status, diag, sizeof(g_ide_status));
        g_ide_status_err = (rc != 0);
        if (g_term_cb) {
            g_term_cb("[IDE] ");
            g_term_cb(diag);
            g_term_cb("\n");
        }
    } else if (hit == 3) { /* Run ELF */
        int pid = elf_exec(g_ide_out_elf, "ide_app");
        if (pid >= 0) {
            ksnprintf(g_ide_status, sizeof(g_ide_status), "Launched %s (PID %d in Ring 3)", g_ide_out_elf, pid);
            g_ide_status_err = 0;
            if (g_focus_cb) g_focus_cb(GUI_WIN_TERM);
        } else {
            ksnprintf(g_ide_status, sizeof(g_ide_status), "Run failed: build %s first!", g_ide_out_elf);
            g_ide_status_err = 1;
        }
    } else if (hit == 4) { /* Ask AI */
        apps_gemini_ask_ctx("Review or enhance this AI-OS C program (keep it compatible with AI-OS cc):", g_ide_src);
        if (g_focus_cb) g_focus_cb(GUI_WIN_GEMINI);
    }
}

void apps_key_ide(char c)
{
    if (c == 3 || c == 24) {
        int n = clip_set(g_ide_src, (size_t)g_ide_len);
        if (c == 24) { g_ide_len = 0; g_ide_src[0] = '\0'; }
        ksnprintf(g_ide_status, sizeof(g_ide_status), c == 24 ? "Cut %d B" : "Copied %d B", n);
        g_ide_status_err = 0;
    } else if (c == 22) {
        char cbuf[512];
        int n = clip_get(cbuf, sizeof(cbuf));
        for (int k = 0; k < n && g_ide_len + 1 < IDE_BUF_CAP; ++k) {
            g_ide_src[g_ide_len++] = cbuf[k];
        }
        g_ide_src[g_ide_len] = '\0';
        ksnprintf(g_ide_status, sizeof(g_ide_status), "Pasted %d B", n);
        g_ide_status_err = 0;
    } else if (c == '\b' || c == 127) {
        if (g_ide_len > 0) g_ide_src[--g_ide_len] = '\0';
    } else if (c == '\t') {
        for (int k = 0; k < 4 && g_ide_len + 1 < IDE_BUF_CAP; ++k)
            g_ide_src[g_ide_len++] = ' ';
        g_ide_src[g_ide_len] = '\0';
    } else if (c == '\n' || (c >= 32 && c < 127)) {
        if (g_ide_len + 1 < IDE_BUF_CAP) {
            g_ide_src[g_ide_len++] = c;
            g_ide_src[g_ide_len] = '\0';
        }
    }
}

static uint32_t rd_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint16_t rd_le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

static uint32_t parse_hex_color(const char *s, uint32_t fallback)
{
    if (!s) return fallback;
    if (*s == '#') s++;
    uint32_t v = 0;
    int n = 0;
    while (s[n] && n < 6) {
        char c = s[n];
        uint32_t d = 0;
        if (c >= '0' && c <= '9') d = (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f') d = (uint32_t)(10 + c - 'a');
        else if (c >= 'A' && c <= 'F') d = (uint32_t)(10 + c - 'A');
        else break;
        v = (v << 4) | d;
        n++;
    }
    return (n == 6) ? v : fallback;
}

static void draw_browser_img(int32_t x, int32_t y, int32_t max_w, int32_t max_h,
                             const char *src_url, int32_t *out_h)
{
    *out_h = 0;
    const char *vpath = src_url;
    if (kstrncmp(vpath, "file://", 7) == 0) vpath += 7;
    if (vpath[0] != '/') return;

    const void *raw = 0;
    size_t sz = 0;
    if (vfs_read_file(vpath, &raw, &sz) != 0 || !raw || sz < 24) return;
    const uint8_t *b = (const uint8_t *)raw;

    if (sz >= 8 && b[0] == 0x89u && b[1] == 'P' && b[2] == 'N' && b[3] == 'G') {
        uint32_t pw = 0, ph = 0, *argb = 0;
        if (png_decode(b, sz, &pw, &ph, &argb) == 0 && argb && pw > 0 && ph > 0) {
            int32_t dw = (int32_t)pw, dh = (int32_t)ph;
            if (dw > max_w) { dh = (dh * max_w) / dw; dw = max_w; }
            if (dh > max_h) { dw = (dw * max_h) / dh; dh = max_h; }
            if (dw >= 1 && dh >= 1) {
                fb_draw_rect((uint32_t)x, (uint32_t)y, (uint32_t)(dw + 2), (uint32_t)(dh + 2), COL_WIN_BORDER);
                for (int32_t yy = 0; yy < dh; ++yy) {
                    int32_t sy = (yy * (int32_t)ph) / dh;
                    for (int32_t xx = 0; xx < dw; ++xx) {
                        int32_t sx = (xx * (int32_t)pw) / dw;
                        fb_fill_rect((uint32_t)(x + 1 + xx), (uint32_t)(y + 1 + yy), 1u, 1u, argb[(size_t)sy * pw + sx] & 0xFFFFFFu);
                    }
                }
                *out_h = dh + 6;
            }
            kfree(argb);
        }
        return;
    }

    if (sz < 54 || b[0] != 'B' || b[1] != 'M') return;

    uint32_t off = rd_le32(b + 10);
    int32_t bw = (int32_t)rd_le32(b + 18);
    int32_t bh = (int32_t)rd_le32(b + 22);
    uint16_t bpp = rd_le16(b + 28);
    int top_down = (bh < 0);
    if (bh < 0) bh = -bh;
    if (bw <= 0 || bh <= 0 || (bpp != 24 && bpp != 32)) return;

    int32_t dw = bw, dh = bh;
    if (dw > max_w) { dh = (dh * max_w) / dw; dw = max_w; }
    if (dh > max_h) { dw = (dw * max_h) / dh; dh = max_h; }
    if (dw < 1 || dh < 1) return;

    uint32_t stride = (((uint32_t)bw * bpp + 31u) / 32u) * 4u;
    int bps = bpp / 8;
    fb_draw_rect((uint32_t)x, (uint32_t)y, (uint32_t)(dw + 2), (uint32_t)(dh + 2), COL_WIN_BORDER);
    for (int32_t yy = 0; yy < dh; ++yy) {
        int32_t sy = (yy * bh) / dh;
        int32_t r = top_down ? sy : (bh - 1 - sy);
        size_t roff = (size_t)off + (size_t)r * stride;
        if (roff + (size_t)bw * (size_t)bps > sz) continue;
        const uint8_t *row = b + roff;
        for (int32_t xx = 0; xx < dw; ++xx) {
            int32_t sx = (xx * bw) / dw;
            uint32_t col = ((uint32_t)row[sx * bps + 2] << 16) |
                           ((uint32_t)row[sx * bps + 1] << 8) |
                           (uint32_t)row[sx * bps + 0];
            fb_fill_rect((uint32_t)(x + 1 + xx), (uint32_t)(y + 1 + yy), 1u, 1u, col);
        }
    }
    *out_h = dh + 6;
}

/* ==================== WEB BROWSER RENDER & EVENTS ==================== */
void apps_draw_browser(int32_t x, int32_t y, int32_t w, int32_t h, int focused, int32_t mx, int32_t my)
{
    (void)g_imgs;      /* Reserved for future image gallery */
    (void)g_img_count;
    (void)g_scroll_y;
    (void)g_viewport_h;
    
    int32_t cx = x + 10;
    int32_t cy = y + TITLEBAR_H + 8;
    int32_t cw = w - 20;

    int32_t url_w = cw - 116;
    fb_fill_rect((uint32_t)cx, (uint32_t)cy, (uint32_t)url_w, 24, 0x09111E);
    fb_draw_rect((uint32_t)cx, (uint32_t)cy, (uint32_t)url_w, 24, focused ? COL_ACCENT : COL_WIN_BORDER);
    char udisp[80];
    ksnprintf(udisp, sizeof(udisp), "%s%s", g_url, (focused && ((timer_ticks() / 40) % 2) == 0) ? "_" : "");
    fb_draw_text_scaled((uint32_t)(cx + 6), (uint32_t)(cy + 4), COL_TEXT, 0, 1, 1, udisp);

    draw_btn(cx + url_w + 6,  cy, 44, 24, "Go",
             pt_in(mx, my, cx + url_w + 6, cy, 44, 24) ? COL_BTN_HOVER : COL_BTN_BG, COL_GREEN, COL_TEXT);
    draw_btn(cx + url_w + 56, cy, 58, 24, "Home",
             pt_in(mx, my, cx + url_w + 56, cy, 58, 24) ? COL_BTN_HOVER : COL_BTN_BG, COL_ACCENT, COL_TEXT);
    cy += 32;

    int32_t view_h = h - TITLEBAR_H - 76;
    fb_fill_rect((uint32_t)cx, (uint32_t)cy, (uint32_t)cw, (uint32_t)view_h, 0x0B1424);
    fb_draw_rect((uint32_t)cx, (uint32_t)cy, (uint32_t)cw, (uint32_t)view_h, COL_WIN_BORDER);

    if (!g_page_raw) return;
    (void)g_page_raw_len;
    
    /* Lightweight HTML parser + word-wrapped renderer */
    g_link_count = 0;
    int32_t rx = cx + 10, ry = cy + 8;
    int32_t max_rx = cx + cw - 12;
    int32_t max_ry = cy + view_h - 18;
    uint32_t cur_col = COL_TEXT;
    int in_link = 0, skip_head = 0;
    char cur_href[256] = "";
    int32_t link_x0 = rx;

    const char *p = g_page_raw;
    char word[96];
    int wi = 0;

    while (*p && ry < max_ry) {
        if (*p == '<') {
            /* Flush word before tag */
            if (wi > 0) {
                word[wi] = '\0';
                int32_t ww = wi * 8;
                if (rx + ww > max_rx) { rx = cx + 10; ry += 18; if (ry >= max_ry) break; }
                fb_draw_text_scaled((uint32_t)rx, (uint32_t)ry, in_link ? COL_ACCENT : cur_col, 0, 1, 1, word);
                rx += ww; wi = 0;
            }
            p++;
            char tag[128];
            int ti = 0;
            while (*p && *p != '>') {
                if (ti + 1 < (int)sizeof(tag)) tag[ti++] = *p;
                p++;
            }
            if (*p == '>') p++;
            tag[ti] = '\0';

            if (kstrncmp(tag, "head", 4) == 0 || kstrncmp(tag, "script", 6) == 0 || kstrncmp(tag, "style", 5) == 0)
                skip_head = 1;
            else if (kstrncmp(tag, "/head", 5) == 0 || kstrncmp(tag, "/script", 7) == 0 || kstrncmp(tag, "/style", 6) == 0)
                skip_head = 0;
            else if (kstrncmp(tag, "img ", 4) == 0) {
                const char *sf = tag;
                char img_src[128] = "";
                while (*sf) {
                    if (kstrncmp(sf, "src=\"", 5) == 0) {
                        sf += 5;
                        int si = 0;
                        while (*sf && *sf != '"' && si + 1 < 128) img_src[si++] = *sf++;
                        img_src[si] = '\0';
                        break;
                    }
                    sf++;
                }
                if (img_src[0]) {
                    if (rx > cx + 10) { rx = cx + 10; ry += 18; }
                    int32_t ih = 0;
                    int32_t avail_h = max_ry - ry;
                    if (avail_h > 20) {
                        draw_browser_img(rx, ry, cw - 24, avail_h > 140 ? 140 : avail_h, img_src, &ih);
                        ry += ih;
                    }
                }
            } else if (kstrncmp(tag, "hr", 2) == 0) {
                if (rx > cx + 10) { rx = cx + 10; ry += 12; }
                fb_fill_rect((uint32_t)rx, (uint32_t)(ry + 4), (uint32_t)(cw - 24), 1, COL_WIN_BORDER);
                ry += 12;
            } else if (kstrncmp(tag, "h1", 2) == 0 || kstrncmp(tag, "h2", 2) == 0 || kstrncmp(tag, "h3", 2) == 0) {
                if (rx > cx + 10) { rx = cx + 10; ry += 20; }
                cur_col = COL_WARN;
            } else if (kstrncmp(tag, "/h1", 3) == 0 || kstrncmp(tag, "/h2", 3) == 0 || kstrncmp(tag, "/h3", 3) == 0) {
                cur_col = COL_TEXT; rx = cx + 10; ry += 22;
            } else if (kstrncmp(tag, "p", 1) == 0 || kstrncmp(tag, "br", 2) == 0 || kstrncmp(tag, "li", 2) == 0 || kstrncmp(tag, "div", 3) == 0) {
                if (rx > cx + 10) { rx = cx + 10; ry += 18; }
                /* Basic inline CSS style="color:#RRGGBB" */
                const char *st = tag;
                while (*st) {
                    if (kstrncmp(st, "color:#", 7) == 0) {
                        cur_col = parse_hex_color(st + 6, cur_col);
                        break;
                    }
                    st++;
                }
                if (kstrncmp(tag, "li", 2) == 0 && ry < max_ry) {
                    fb_draw_text_scaled((uint32_t)rx, (uint32_t)ry, COL_GREEN, 0, 1, 1, "* ");
                    rx += 16;
                }
            } else if (kstrncmp(tag, "/p", 2) == 0 || kstrncmp(tag, "/li", 3) == 0 || kstrncmp(tag, "/div", 4) == 0) {
                cur_col = COL_TEXT; rx = cx + 10; ry += 18;
            } else if (tag[0] == 'b' && tag[1] == '\0') {
                cur_col = COL_GREEN;
            } else if (kstrcmp(tag, "/b") == 0) {
                cur_col = COL_TEXT;
            } else if (kstrncmp(tag, "a ", 2) == 0) {
                in_link = 1; link_x0 = rx;
                const char *hf = tag;
                cur_href[0] = '\0';
                while (*hf) {
                    if (kstrncmp(hf, "href=\"", 6) == 0) {
                        hf += 6;
                        int hi = 0;
                        while (*hf && *hf != '"' && hi + 1 < 128) cur_href[hi++] = *hf++;
                        cur_href[hi] = '\0';
                        break;
                    }
                    hf++;
                }
            } else if (kstrncmp(tag, "/a", 2) == 0 && in_link) {
                if (g_link_count < MAX_BROWSER_LINKS && rx > link_x0 && cur_href[0]) {
                    fb_fill_rect((uint32_t)link_x0, (uint32_t)(ry + 15), (uint32_t)(rx - link_x0), 1, COL_ACCENT);
                    BrowserLink *lnk = &g_links[g_link_count++];
                    lnk->x = link_x0; lnk->y = ry; lnk->w = rx - link_x0; lnk->h = 17;
                    kstrncpy(lnk->href, cur_href, sizeof(lnk->href));
                }
                in_link = 0;
            }
            continue;
        }

        if (skip_head) { p++; continue; }

        char ch = *p++;
        if (ch == '&') {
            if (kstrncmp(p, "amp;", 4) == 0)       { ch = '&'; p += 4; }
            else if (kstrncmp(p, "lt;", 3) == 0)   { ch = '<'; p += 3; }
            else if (kstrncmp(p, "gt;", 3) == 0)   { ch = '>'; p += 3; }
            else if (kstrncmp(p, "quot;", 5) == 0) { ch = '"'; p += 5; }
            else if (kstrncmp(p, "nbsp;", 5) == 0) { ch = ' '; p += 5; }
        }

        if (ch == '\r') continue;
        if (ch == '\n' || ch == ' ' || ch == '\t') {
            if (wi > 0) {
                word[wi] = '\0';
                int32_t ww = wi * 8;
                if (rx + ww > max_rx) { rx = cx + 10; ry += 18; if (ry >= max_ry) break; }
                fb_draw_text_scaled((uint32_t)rx, (uint32_t)ry, in_link ? COL_ACCENT : cur_col, 0, 1, 1, word);
                rx += ww; wi = 0;
            }
            if (ch == '\n' && g_page_raw[0] != '<') {
                rx = cx + 10; ry += 18;
            } else if (rx > cx + 10) {
                rx += 8;
            }
            continue;
        }
        if (wi + 1 < (int)sizeof(word)) word[wi++] = ch;
    }

    if (wi > 0 && ry < max_ry) {
        word[wi] = '\0';
        fb_draw_text_scaled((uint32_t)rx, (uint32_t)ry, in_link ? COL_ACCENT : cur_col, 0, 1, 1, word);
    }

    fb_draw_text_scaled((uint32_t)cx, (uint32_t)(y + h - 24), COL_MUTED, 0, 1, 1, g_page_status);
}

void apps_click_browser(int32_t x, int32_t y, int32_t w, int32_t h, int32_t mx, int32_t my)
{
    (void)h;
    int32_t cx = x + 10;
    int32_t cy = y + TITLEBAR_H + 8;
    int32_t cw = w - 20;
    int32_t url_w = cw - 116;

    if (pt_in(mx, my, cx + url_w + 6, cy, 44, 24)) {
        apps_browser_open(g_url);
        return;
    }
    if (pt_in(mx, my, cx + url_w + 56, cy, 58, 24)) {
        apps_browser_open("file:///home/welcome.html");
        return;
    }
    for (int i = 0; i < g_link_count; ++i) {
        if (pt_in(mx, my, g_links[i].x, g_links[i].y, g_links[i].w, g_links[i].h)) {
            apps_browser_open(g_links[i].href);
            return;
        }
    }
}

void apps_key_browser(char c)
{
    if (c == 3) {
        (void)clip_set(g_url, (size_t)g_url_len);
        kstrncpy(g_page_status, "URL Copied", sizeof(g_page_status));
    } else if (c == 22) {
        char cbuf[128];
        int n = clip_get(cbuf, sizeof(cbuf));
        for (int k = 0; k < n && g_url_len + 1 < (int)sizeof(g_url); ++k) {
            if (cbuf[k] == '\n' || cbuf[k] == '\r') break;
            if (cbuf[k] >= 32 && cbuf[k] < 127) g_url[g_url_len++] = cbuf[k];
        }
        g_url[g_url_len] = '\0';
    } else if (c == '\n') {
        g_url[g_url_len] = '\0';
        apps_browser_open(g_url);
    } else if (c == '\b' || c == 127) {
        if (g_url_len > 0) g_url[--g_url_len] = '\0';
    } else if (c >= 32 && c < 127 && g_url_len + 1 < (int)sizeof(g_url)) {
        g_url[g_url_len++] = c;
        g_url[g_url_len] = '\0';
    }
}

/* ==================== GEMINI AI RENDER & EVENTS ==================== */
static void strip_fences_to_ide(const char *txt)
{
    const char *p = txt;
    /* Find opening ``` if present */
    const char *f = p;
    while (*f) {
        if (f[0] == '`' && f[1] == '`' && f[2] == '`') {
            f += 3;
            while (*f && *f != '\n') f++;
            if (*f == '\n') f++;
            char clean[IDE_BUF_CAP];
            size_t n = 0;
            while (*f && !(f[0] == '`' && f[1] == '`' && f[2] == '`') && n + 1 < sizeof(clean))
                clean[n++] = *f++;
            clean[n] = '\0';
            apps_ide_set_code(clean);
            return;
        }
        f++;
    }
    apps_ide_set_code(txt);
}

void apps_draw_gemini(int32_t x, int32_t y, int32_t w, int32_t h, int focused, int32_t mx, int32_t my)
{
    int32_t cx = x + 10;
    int32_t cy = y + TITLEBAR_H + 8;
    int32_t cw = w - 20;

    char ep_line[96];
    ksnprintf(ep_line, sizeof(ep_line), "Endpoint: %s | Key: %s",
              gemini_get_endpoint(), gemini_get_api_key()[0] ? "SET" : "host env");
    fb_draw_text_scaled((uint32_t)cx, (uint32_t)cy, COL_MUTED, 0, 1, 1, ep_line);
    cy += 20;

    fb_fill_rect((uint32_t)cx, (uint32_t)cy, (uint32_t)cw, 26, 0x09111E);
    fb_draw_rect((uint32_t)cx, (uint32_t)cy, (uint32_t)cw, 26, focused ? COL_ACCENT : COL_WIN_BORDER);
    char pdisp[84];
    int start = (g_gem_plen > 68) ? (g_gem_plen - 68) : 0;
    ksnprintf(pdisp, sizeof(pdisp), "> %s%s", g_gem_prompt + start,
              (focused && ((timer_ticks() / 40) % 2) == 0) ? "_" : "");
    fb_draw_text_scaled((uint32_t)(cx + 6), (uint32_t)(cy + 5), COL_TEXT, 0, 1, 1, pdisp);
    cy += 32;

    draw_btn(cx,       cy, 88, 24, "Send",      pt_in(mx, my, cx, cy, 88, 24) ? COL_BTN_HOVER : COL_BTN_BG, COL_GREEN, COL_TEXT);
    draw_btn(cx + 96,  cy, 96, 24, "Gen C App", pt_in(mx, my, cx + 96, cy, 96, 24) ? COL_BTN_HOVER : COL_BTN_BG, COL_ACCENT, COL_TEXT);
    draw_btn(cx + 200, cy, 88, 24, "-> C-IDE",  pt_in(mx, my, cx + 200, cy, 88, 24) ? COL_BTN_HOVER : COL_BTN_BG, COL_PURPLE, COL_TEXT);
    draw_btn(cx + 296, cy, 88, 24, "Save .c",   pt_in(mx, my, cx + 296, cy, 88, 24) ? COL_BTN_HOVER : COL_BTN_BG, COL_WARN, COL_TEXT);
    cy += 32;

    int32_t box_h = h - TITLEBAR_H - 116;
    fb_fill_rect((uint32_t)cx, (uint32_t)cy, (uint32_t)cw, (uint32_t)box_h, 0x09111E);
    fb_draw_rect((uint32_t)cx, (uint32_t)cy, (uint32_t)cw, (uint32_t)box_h, COL_WIN_BORDER);

    int max_cols = (cw - 16) / 8;
    int max_rows = (box_h - 14) / 18;
    if (max_cols > 80) max_cols = 80;

    char line[84];
    int row = 0, col = 0;
    for (int i = 0; g_gem_reply[i] && row < max_rows; ++i) {
        char c = g_gem_reply[i];
        if (c == '\r') continue;
        if (c == '\n' || col >= max_cols) {
            line[col] = '\0';
            fb_draw_text_scaled((uint32_t)(cx + 8), (uint32_t)(cy + 8 + row * 18), COL_TEXT, 0, 1, 1, line);
            row++; col = 0;
            if (c == '\n') continue;
        }
        line[col++] = c;
    }
    if (row < max_rows && col > 0) {
        line[col] = '\0';
        fb_draw_text_scaled((uint32_t)(cx + 8), (uint32_t)(cy + 8 + row * 18), COL_TEXT, 0, 1, 1, line);
    }

    fb_draw_text_scaled((uint32_t)cx, (uint32_t)(y + h - 24), COL_MUTED, 0, 1, 1, g_gem_status);
}

void apps_click_gemini(int32_t x, int32_t y, int32_t w, int32_t h, int32_t mx, int32_t my)
{
    (void)w; (void)h;
    int32_t cx = x + 10;
    int32_t cy = y + TITLEBAR_H + 8 + 20 + 32;

    if (pt_in(mx, my, cx, cy, 88, 24)) {
        apps_gemini_ask_ctx(g_gem_prompt, 0);
    } else if (pt_in(mx, my, cx + 96, cy, 96, 24)) {
        char full[360];
        ksnprintf(full, sizeof(full),
                  "Write a minimal C program for AI-OS cc (int main(), print(), print_int(), sleep_ms()): %s",
                  g_gem_prompt);
        int code = gemini_ask(full, 0, g_gem_reply, sizeof(g_gem_reply));
        ksnprintf(g_gem_status, sizeof(g_gem_status), (code >= 100) ? "HTTP %d OK" : "Err (%d)", code);
    } else if (pt_in(mx, my, cx + 200, cy, 88, 24)) {
        strip_fences_to_ide(g_gem_reply);
        if (g_focus_cb) g_focus_cb(GUI_WIN_IDE);
    } else if (pt_in(mx, my, cx + 296, cy, 88, 24)) {
        strip_fences_to_ide(g_gem_reply);
        vfs_write_file("/home/ai_prog.c", g_gem_reply, kstrlen(g_gem_reply));
        kstrncpy(g_gem_status, "Saved /home/ai_prog.c", sizeof(g_gem_status));
    }
}

void apps_key_gemini(char c)
{
    if (c == 3) {
        int n = clip_set(g_gem_reply, kstrlen(g_gem_reply));
        ksnprintf(g_gem_status, sizeof(g_gem_status), "Copied reply (%d B)", n);
    } else if (c == 22) {
        char cbuf[128];
        int n = clip_get(cbuf, sizeof(cbuf));
        for (int k = 0; k < n && g_gem_plen + 1 < (int)sizeof(g_gem_prompt); ++k) {
            if (cbuf[k] == '\n' || cbuf[k] == '\r') break;
            if (cbuf[k] >= 32 && cbuf[k] < 127) g_gem_prompt[g_gem_plen++] = cbuf[k];
        }
        g_gem_prompt[g_gem_plen] = '\0';
    } else if (c == '\n') {
        apps_gemini_ask_ctx(g_gem_prompt, 0);
    } else if (c == '\b' || c == 127) {
        if (g_gem_plen > 0) g_gem_prompt[--g_gem_plen] = '\0';
    } else if (c >= 32 && c < 127 && g_gem_plen + 1 < (int)sizeof(g_gem_prompt)) {
        g_gem_prompt[g_gem_plen++] = c;
        g_gem_prompt[g_gem_plen] = '\0';
    }
}

/* ==================== CRASH MANAGER RENDER & EVENTS ==================== */
static int  g_crash_sel = 0;
static char g_crash_status[64] = "Ring-3 Exception Isolation: ACTIVE";

void apps_draw_crash(int32_t x, int32_t y, int32_t w, int32_t h, int32_t mx, int32_t my)
{
    int32_t cx = x + 12;
    int32_t cy = y + TITLEBAR_H + 10;
    int32_t cw = w - 24;
    char line[96];

    int cnt = crash_count();
    uint64_t used_mib  = (pmm_used_pages_count() * PAGE_SIZE) / (1024ULL * 1024ULL);
    uint64_t total_mib = (pmm_total_pages() * PAGE_SIZE) / (1024ULL * 1024ULL);
    ksnprintf(line, sizeof(line), "Kernel: HEALTHY | Caught Faults: %d | RAM: %llu/%llu MiB",
              cnt, (unsigned long long)used_mib, (unsigned long long)total_mib);
    fb_draw_text_scaled((uint32_t)cx, (uint32_t)cy, cnt > 0 ? COL_WARN : COL_GREEN, 0, 1, 1, line);
    cy += 22;

    fb_draw_text_scaled((uint32_t)cx, (uint32_t)cy, COL_ACCENT, 0, 1, 1, "#   PID  TASK            VEC  RIP               CR2");
    cy += 18;
    fb_fill_rect((uint32_t)cx, (uint32_t)cy, (uint32_t)cw, 1, COL_WIN_BORDER);
    cy += 6;

    if (cnt == 0) {
        fb_draw_text_scaled((uint32_t)cx, (uint32_t)(cy + 8), COL_MUTED, 0, 1, 1,
                            "No crashes recorded. Click [Test #PF] or [Test #DE] below to test!");
    } else {
        if (g_crash_sel >= cnt) g_crash_sel = cnt - 1;
        int show = (cnt > 7) ? 7 : cnt;
        int start = cnt - show;
        for (int i = 0; i < show; ++i) {
            const CrashRecord *r = crash_get(start + i);
            if (!r) continue;
            int32_t ry = cy + i * 20;
            if (start + i == g_crash_sel)
                fb_fill_rect((uint32_t)cx, (uint32_t)(ry - 1), (uint32_t)cw, 18, 0x261B2E);
            ksnprintf(line, sizeof(line), "#%-2u %-4u %-15s %-4u 0x%-15llx 0x%llx",
                      r->id, r->pid, r->task_name, (unsigned)r->vector,
                      (unsigned long long)r->rip, (unsigned long long)r->cr2);
            fb_draw_text_scaled((uint32_t)cx, (uint32_t)ry, COL_RED, 0, 1, 1, line);
        }

        const CrashRecord *sel = crash_get(g_crash_sel);
        if (sel) {
            int32_t dy = y + h - 108;
            fb_fill_rect((uint32_t)cx, (uint32_t)dy, (uint32_t)cw, 44, 0x0B1322);
            fb_draw_rect((uint32_t)cx, (uint32_t)dy, (uint32_t)cw, 44, COL_WIN_BORDER);
            ksnprintf(line, sizeof(line), "Fault: %s (err=0x%llx) @ %llu ms",
                      sel->exc_name, (unsigned long long)sel->err_code, (unsigned long long)sel->uptime_ms);
            fb_draw_text_scaled((uint32_t)(cx + 8), (uint32_t)(dy + 5), COL_WARN, 0, 1, 1, line);
            ksnprintf(line, sizeof(line), "RSP=0x%llx  RIP=0x%llx  CR2=0x%llx",
                      (unsigned long long)sel->rsp, (unsigned long long)sel->rip, (unsigned long long)sel->cr2);
            fb_draw_text_scaled((uint32_t)(cx + 8), (uint32_t)(dy + 23), COL_TEXT, 0, 1, 1, line);
        }
    }

    int32_t by = y + h - 54;
    static const char *blab[5] = { "Test #PF", "Test #DE", "Save Report", "Ask Gemini", "Clear Log" };
    static const int32_t bws[5] = { 92, 92, 108, 102, 92 };
    int32_t bx = cx;
    for (int i = 0; i < 5; ++i) {
        int hov = pt_in(mx, my, bx, by, bws[i], 24);
        uint32_t bd = (i < 2) ? COL_RED : (i == 2 ? COL_GREEN : (i == 3 ? COL_PURPLE : COL_ACCENT));
        draw_btn(bx, by, bws[i], 24, blab[i], hov ? COL_BTN_HOVER : COL_BTN_BG, bd, COL_TEXT);
        bx += bws[i] + 8;
    }

    fb_draw_text_scaled((uint32_t)cx, (uint32_t)(y + h - 22), COL_MUTED, 0, 1, 1, g_crash_status);
}

void apps_click_crash(int32_t x, int32_t y, int32_t w, int32_t h, int32_t mx, int32_t my)
{
    int32_t cx = x + 12;
    int32_t list_y = y + TITLEBAR_H + 10 + 22 + 24;
    int cnt = crash_count();
    int show = (cnt > 7) ? 7 : cnt;
    int start = cnt - show;
    for (int i = 0; i < show; ++i) {
        if (pt_in(mx, my, cx, list_y + i * 20, w - 24, 19)) {
            g_crash_sel = start + i;
            return;
        }
    }

    int32_t by = y + h - 54;
    static const int32_t bws[5] = { 92, 92, 108, 102, 92 };
    int32_t bx = cx;
    for (int i = 0; i < 5; ++i) {
        if (pt_in(mx, my, bx, by, bws[i], 24)) {
            if (i == 0) {
                int pid = crash_trigger_test(0);
                ksnprintf(g_crash_status, sizeof(g_crash_status), "Triggered #PF test (PID %d)", pid);
            } else if (i == 1) {
                int pid = crash_trigger_test(1);
                ksnprintf(g_crash_status, sizeof(g_crash_status), "Triggered #DE test (PID %d)", pid);
            } else if (i == 2) {
                int rc = crash_save_report("/home/crash_report.txt");
                kstrncpy(g_crash_status, rc == 0 ? "Saved -> /home/crash_report.txt" : "Save error",
                         sizeof(g_crash_status));
            } else if (i == 3) {
                const CrashRecord *r = crash_get(g_crash_sel);
                char q[220];
                if (r) {
                    ksnprintf(q, sizeof(q), "Explain Ring-3 crash '%s' in %s at RIP=0x%llx CR2=0x%llx err=0x%llx",
                              r->exc_name, r->task_name, (unsigned long long)r->rip,
                              (unsigned long long)r->cr2, (unsigned long long)r->err_code);
                } else {
                    kstrncpy(q, "How does AI-OS isolate Ring-3 CPU exceptions?", sizeof(q));
                }
                apps_gemini_ask_ctx(q, 0);
                if (g_focus_cb) g_focus_cb(GUI_WIN_GEMINI);
            } else if (i == 4) {
                crash_clear();
                g_crash_sel = 0;
                kstrncpy(g_crash_status, "Crash log cleared", sizeof(g_crash_status));
            }
            return;
        }
        bx += bws[i] + 8;
    }
}
