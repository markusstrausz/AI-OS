#include "gui/apps.h"
#include "gui/textpane.h"
#include "gui/menus.h"

#include "dev/cc.h"
#include "dev/clip.h"
#include "dev/crash.h"
#include "drivers/ahci.h"
#include "drivers/fb.h"
#include "drivers/ps2.h"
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
static void (*g_open_dir_cb)(const char *dir) = 0;

void apps_set_open_dir(void (*fn)(const char *dir)) { g_open_dir_cb = fn; }

/* --- IDE state --- */
#define IDE_MAX_TEXT (256 * 1024)
static char g_ide_path[160]    = "/home/hello_dev.c";
static char g_ide_out_elf[164] = "/home/hello_dev.elf";
static TextEd g_ide;               /* the program text */
static TextEd g_ide_name;          /* the file name field */
static int  g_ide_name_focus = 0;
static int  g_ide_ask = 0;         /* waiting for the second click: 1 New, 2 load, 3 replace file */
static char g_ide_load_ask[160];
static char g_ide_status[160] = "Ready (Click Build CC then Run ELF)";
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
    int32_t ty = y + (h - 8) / 2;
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
    char tmp[164];
    ksnprintf(tmp, sizeof(tmp), "%s.elf", out);
    kstrncpy(out, tmp, cap);
}

static int  ide_may_discard(int action);
static void ide_set_path(const char *path);

void apps_ide_load(const char *path)
{
    if (!path || !path[0]) return;
    if (g_ide_ask == 2 && kstrcmp(path, g_ide_load_ask) != 0) g_ide_ask = 0;
    kstrncpy(g_ide_load_ask, path, sizeof(g_ide_load_ask));
    if (!ide_may_discard(2)) return;

    const void *data = 0;
    size_t sz = 0;
    if (kstrlen(path) >= sizeof(g_ide_path)) {
        kstrncpy(g_ide_status, "Pfad zu lang", sizeof(g_ide_status));
        g_ide_status_err = 1;
        return;
    }
    g_ide_status_err = 0;
    if (vfs_read_file(path, &data, &sz) == 0 && data) {
        if (sz > IDE_MAX_TEXT || !te_set(&g_ide, (const char *)data, (int)sz)) {
            ksnprintf(g_ide_status, sizeof(g_ide_status), "%s ist zu groß (ueber %d KB)", path, IDE_MAX_TEXT / 1024);
            g_ide_status_err = 1;
            return;
        }
        ksnprintf(g_ide_status, sizeof(g_ide_status), "Loaded %s (%d B)", path, (int)sz);
    } else {
        static const char tmpl[] = "int main() {\n    print(\"Hello AI-OS!\\n\");\n    return 0;\n}\n";
        (void)te_set(&g_ide, tmpl, (int)sizeof(tmpl) - 1);
        ksnprintf(g_ide_status, sizeof(g_ide_status), "New C file: %s", path);
    }
    ide_set_path(path);
}

void apps_ide_set_code(const char *code)
{
    if (!code) return;
    /* As one step, so Undo brings the own program back */
    te_goto(&g_ide, 0, 0);
    g_ide.anc = g_ide.n;
    int ok = te_insert(&g_ide, code, (int)kstrlen(code));
    te_goto(&g_ide, 0, 0);
    te_show(&g_ide);
    g_ide_status_err = !ok;
    kstrncpy(g_ide_status, ok ? "Updated from Gemini AI (Undo brings your text back)" : "Code is too long", sizeof(g_ide_status));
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
                  "<h1>%s</h1>"
                  "<p>Failed to load <b>%s</b></p>"
                  "<p>Error %d: %s</p>"
                  "<p><a href=\"file:///home/welcome.html\">Back to Home</a></p>",
                  (code == NET_HTTP_ERR_CERT || code == NET_HTTP_ERR_DOWNGRADE) ? "Connection Not Secure" : "Connection Error",
                  url, code, net_http_strerror(code));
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
    te_init(&g_ide, IDE_MAX_TEXT);
    g_ide.indent = 1;
    te_init(&g_ide_name, (int)sizeof(g_ide_path) - 1);
    apps_ide_load("/home/hello_dev.c");
    apps_browser_open("file:///home/welcome.html");
}

/* ==================== C-IDE RENDER & EVENTS ==================== */
static TextPane ide_pane(int32_t x, int32_t y, int32_t w, int32_t h)
{
    TextPane p = { x + 10, y + TITLEBAR_H + 40, w - 20, h - TITLEBAR_H - 72, 40 };
    return p;
}

static TextPane ide_path_pane(int32_t x, int32_t y, int32_t w)
{
    TextPane p = { x + 66, y + TITLEBAR_H + 10, w - 76, 24, 0 };
    return p;
}

static void ide_say(int err, const char *msg)
{
    kstrncpy(g_ide_status, msg, sizeof(g_ide_status));
    g_ide_status_err = err;
}

/* Asks once before unsaved text is thrown away: the same action again goes through */
static int ide_may_discard(int action)
{
    if (!te_dirty(&g_ide) || g_ide_ask == action) { g_ide_ask = 0; return 1; }
    g_ide_ask = action;
    ide_say(1, "Nicht gespeicherte Änderungen! Erst Save - oder nochmal wählen zum Verwerfen");
    return 0;
}

static void ide_set_path(const char *path)
{
    kstrncpy(g_ide_path, path, sizeof(g_ide_path));
    derive_elf_path(g_ide_path, g_ide_out_elf, sizeof(g_ide_out_elf));
    (void)te_set(&g_ide_name, g_ide_path, (int)kstrlen(g_ide_path));
    g_ide_name_focus = 0;
}

static int ide_save(void)
{
    size_t n = 0;
    char *out = te_export(&g_ide, &n);
    int rc = out ? vfs_write_file(g_ide_path, out, n) : -1;
    if (out) kfree(out);
    if (rc != 0) {
        ksnprintf(g_ide_status, sizeof(g_ide_status), "NICHT gespeichert: %s (voll, schreibgeschützt oder Stick entfernt?)", g_ide_path);
        g_ide_status_err = 1;
        return -1;
    }
    te_mark_saved(&g_ide);
    int disk = kstrncmp(g_ide_path, "/home/", 6) == 0 && ahci_is_ready() && ahci_vfs_sync() == 0;
    int ram = !disk && kstrncmp(g_ide_path, "/disk", 5) != 0 && kstrncmp(g_ide_path, "/usb", 4) != 0 && kstrncmp(g_ide_path, "/intern", 7) != 0;
    ksnprintf(g_ide_status, sizeof(g_ide_status), "Gespeichert: %s%s (%d B)", g_ide_path,
              disk ? " + SATA" : ram ? " - nur im RAM" : "", (int)n);
    g_ide_status_err = 0;
    return 0;
}

/* Enter in the file name field: save under that name */
static void ide_rename_done(void)
{
    char np[sizeof(g_ide_path)];
    kstrncpy(np, g_ide_name.b, sizeof(np));
    size_t l = kstrlen(np);
    VfsType tp = VFS_FILE;
    if (np[0] != '/' || l < 2 || np[l - 1] == '/') { ide_say(1, "Bitte den ganzen Pfad angeben, z. B. /usb/test.c"); return; }
    int there = vfs_stat(np, &tp, 0) == 0;
    if (there && tp == VFS_DIR) { ide_say(1, "Das ist ein Ordner"); return; }
    if (there && kstrcmp(np, g_ide_path) != 0 && g_ide_ask != 3) {
        g_ide_ask = 3;
        ide_say(1, "Die Datei gibt es schon - nochmal Enter zum Ersetzen, Esc zum Abbrechen");
        return;
    }
    g_ide_ask = 0;
    char old[sizeof(g_ide_path)];
    kstrncpy(old, g_ide_path, sizeof(old));
    ide_set_path(np);
    if (ide_save() != 0) ide_set_path(old);
}

void apps_draw_ide(int32_t x, int32_t y, int32_t w, int32_t h, int focused, int32_t mx, int32_t my)
{
    (void)mx; (void)my;
    TextPane np = ide_path_pane(x, y, w), ep = ide_pane(x, y, w, h);
    fb_draw_text_scaled((uint32_t)(x + 10), (uint32_t)(np.y + 9), COL_MUTED, 0, 1, 1, te_dirty(&g_ide) ? "Datei*" : "Datei");
    tp_draw(&g_ide_name, &np, focused && g_ide_name_focus, 0, focused && g_ide_name_focus ? COL_ACCENT : COL_WIN_BORDER);
    tp_draw(&g_ide, &ep, focused && !g_ide_name_focus, 1, focused && !g_ide_name_focus ? COL_ACCENT : COL_WIN_BORDER);

    char at[40];
    ksnprintf(at, sizeof(at), "Z %d  S %d", te_line_of(&g_ide, g_ide.cur) + 1, te_col_of(&g_ide, g_ide.cur) + 1);
    int32_t aw = (int32_t)kstrlen(at) * 8;
    fb_draw_text_scaled((uint32_t)(x + w - 24 - aw), (uint32_t)(y + h - 24), COL_MUTED, 0, 1, 1, at);
    char st[128];
    int maxc = (int)((w - 44 - aw) / 8);
    kstrncpy(st, g_ide_status, maxc > 0 && maxc < (int)sizeof(st) ? (size_t)maxc : sizeof(st));
    fb_draw_text_scaled((uint32_t)(x + 10), (uint32_t)(y + h - 24), g_ide_status_err ? COL_RED : COL_GREEN, 0, 1, 1, st);
}

void apps_click_ide(int32_t x, int32_t y, int32_t w, int32_t h, int32_t mx, int32_t my)
{
    TextPane np = ide_path_pane(x, y, w), ep = ide_pane(x, y, w, h);
    if (tp_mouse(&g_ide_name, &np, mx, my, TP_DOWN)) {
        if (!g_ide_name_focus) ide_say(0, "Dateiname: Enter speichert unter diesem Namen, Esc bricht ab");
        g_ide_name_focus = 1;
        return;
    }
    if (tp_mouse(&g_ide, &ep, mx, my, TP_DOWN)) { g_ide_name_focus = 0; return; }

}

static void ide_command(int cmd)
{
    if (cmd != C_NEW) g_ide_ask = 0;

    if (cmd == C_NEW) {
        if (!ide_may_discard(1)) return;
        static const char tmpl[] = "int main() {\n    print(\"Hello from app.c!\\n\");\n    return 0;\n}\n";
        char p[40] = "/home/app.c";
        for (int i = 2; i < 100 && vfs_stat(p, 0, 0) == 0; ++i) ksnprintf(p, sizeof(p), "/home/app%d.c", i);
        ide_set_path(p);
        (void)te_set(&g_ide, tmpl, (int)sizeof(tmpl) - 1);
        g_ide.saved_at = -1;
        ksnprintf(g_ide_status, sizeof(g_ide_status), "Neue Datei %s (noch nicht gespeichert)", g_ide_path);
        g_ide_status_err = 0;
    } else if (cmd == C_OPEN) {
        char dir[sizeof(g_ide_path)];
        kstrncpy(dir, g_ide_path, sizeof(dir));
        size_t l = kstrlen(dir);
        while (l > 1 && dir[l - 1] != '/') --l;
        dir[l > 1 ? l - 1 : 1] = '\0';
        if (g_open_dir_cb) g_open_dir_cb(dir);
    } else if (cmd == C_SAVE) {
        (void)ide_save();
    } else if (cmd == C_SAVEAS) {
        g_ide_name_focus = 1;
        g_ide_name.anc = 0;
        g_ide_name.cur = g_ide_name.n;
        ide_say(0, "Neuen Dateinamen eintippen, Enter speichert, Esc bricht ab");
    } else if (cmd == C_BUILD || cmd == C_BUILDRUN) {
        if (ide_save() != 0) return;
        char diag[160];
        int rc = cc_compile_source(g_ide.b, g_ide_out_elf, diag, sizeof(diag));
        ide_say(rc != 0, diag);
        if (rc != 0 && kstrncmp(diag, "Line ", 5) == 0) { /* cursor to the line with the error */
            int ln = 0;
            for (const char *q = diag + 5; *q >= '0' && *q <= '9' && ln < 100000; ++q) ln = ln * 10 + (*q - '0');
            te_goto(&g_ide, te_line_pos(&g_ide, ln - 1), 0);
            te_show(&g_ide);
            g_ide_name_focus = 0;
        }
        if (g_term_cb) {
            g_term_cb("[IDE] ");
            g_term_cb(diag);
            g_term_cb("\n");
        }
        if (rc == 0 && cmd == C_BUILDRUN) ide_command(C_RUN);
    } else if (cmd == C_RUN) {
        int pid = elf_exec(g_ide_out_elf, "ide_app");
        if (pid >= 0) {
            ksnprintf(g_ide_status, sizeof(g_ide_status), "Launched %s (PID %d in Ring 3)", g_ide_out_elf, pid);
            g_ide_status_err = 0;
            if (g_focus_cb) g_focus_cb(GUI_WIN_TERM);
        } else {
            ksnprintf(g_ide_status, sizeof(g_ide_status), "Run failed: build %s first!", g_ide_out_elf);
            g_ide_status_err = 1;
        }
    } else if (cmd == C_ASKAI) {
        apps_gemini_ask_ctx("Review or enhance this AI-OS C program (keep it compatible with AI-OS cc):", g_ide.b);
        if (g_focus_cb) g_focus_cb(GUI_WIN_GEMINI);
    } else if (cmd >= C_UNDO && cmd <= C_ALL) {
        static const char keys[6] = { 26, 25, 24, 3, 22, 1 };
        apps_key_ide(keys[cmd - C_UNDO]);
    }
}

static int ide_state(int cmd)
{
    const TextEd *t = g_ide_name_focus ? &g_ide_name : &g_ide;
    if (cmd == C_UNDO) return t->at == 0 ? MB_OFF : 0;
    if (cmd == C_REDO) return t->at == t->ops ? MB_OFF : 0;
    if (cmd == C_PASTE) return clip_len() == 0 ? MB_OFF : 0;
    return 0;
}

const char *apps_ide_path(void) { return g_ide_path; }

const char *apps_ide_unsaved(size_t *len)
{
    *len = (size_t)g_ide.n;
    return te_dirty(&g_ide) ? g_ide.b : 0;
}

void apps_ide_restore(const char *path, const char *unsaved, size_t len)
{
    te_mark_saved(&g_ide); /* the text of before was asked about already */
    apps_ide_load(path);
    if (unsaved && te_set(&g_ide, unsaved, (int)len)) {
        g_ide.saved_at = -1;
        ide_say(0, "Nicht gespeicherter Text wiederhergestellt - bitte sichern (Strg+S)");
    }
}

void apps_drag_ide(int32_t x, int32_t y, int32_t w, int32_t h, int32_t mx, int32_t my, int up)
{
    TextPane np = ide_path_pane(x, y, w), ep = ide_pane(x, y, w, h);
    (void)tp_mouse(g_ide_name_focus ? &g_ide_name : &g_ide, g_ide_name_focus ? &np : &ep, mx, my, up ? TP_UP : TP_DRAG);
}

void apps_wheel_ide(int32_t wheel) { te_scroll(&g_ide, wheel > 0 ? -3 : 3); }

void apps_key_ide(char c)
{
    uint8_t k = (uint8_t)c;
    TextEd *t = g_ide_name_focus ? &g_ide_name : &g_ide;
    if (g_ide_name_focus && c == '\n') { ide_rename_done(); return; }
    g_ide_ask = 0;
    if (c == 27) {
        if (g_ide_name_focus) { ide_set_path(g_ide_path); ide_say(0, "Abgebrochen"); }
        else t->anc = t->cur;
        return;
    }
    if (k == PS2_CTRL_S) { (void)ide_save(); return; }
    if (g_ide_name_focus && c == 22) { /* file names have one line */
        char one[160];
        int n = clip_get(one, sizeof(one)), m = 0;
        while (m < n && one[m] != '\n' && one[m] != '\r') ++m;
        (void)te_insert(t, one, m);
        te_show(t);
        return;
    }
    if (tp_clip_key(t, c, g_ide_status, sizeof(g_ide_status))) { g_ide_status_err = 0; return; }
    int at = t->at;
    if (!te_key(t, k)) return;
    if (t->full) ide_say(1, "Kein Platz mehr: Datei zu groß für die IDE");
    else if (c == 26) ide_say(0, at ? "Rückgängig" : "Nichts mehr rückgängig zu machen");
    else if (c == 25) ide_say(0, at != t->at ? "Wiederholt" : "Nichts zu wiederholen");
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
        char cbuf[256];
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
            static char clean[sizeof(g_gem_reply)];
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

    (void)mx; (void)my;
    int32_t box_h = h - TITLEBAR_H - 84;
    if (box_h < 20) box_h = 20;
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

static void gemini_command(int cmd)
{
    if (cmd == C_GSEND) {
        apps_gemini_ask_ctx(g_gem_prompt, 0);
    } else if (cmd == C_GGEN) {
        char full[360];
        ksnprintf(full, sizeof(full),
                  "Write a minimal C program for AI-OS cc (int main(), print(), print_int(), sleep_ms()): %s",
                  g_gem_prompt);
        int code = gemini_ask(full, 0, g_gem_reply, sizeof(g_gem_reply));
        ksnprintf(g_gem_status, sizeof(g_gem_status), (code >= 100) ? "HTTP %d OK" : "Err (%d)", code);
    } else if (cmd == C_GIDE) {
        strip_fences_to_ide(g_gem_reply);
        if (g_focus_cb) g_focus_cb(GUI_WIN_IDE);
    } else if (cmd == C_GSAVE) {
        strip_fences_to_ide(g_gem_reply);
        vfs_write_file("/home/ai_prog.c", g_gem_reply, kstrlen(g_gem_reply));
        kstrncpy(g_gem_status, "Saved /home/ai_prog.c", sizeof(g_gem_status));
    } else if (cmd == C_COPY || cmd == C_PASTE) {
        apps_key_gemini(cmd == C_COPY ? 3 : 22);
    }
}

void apps_key_gemini(char c)
{
    if (c == 3) {
        int n = clip_set(g_gem_reply, kstrlen(g_gem_reply));
        ksnprintf(g_gem_status, sizeof(g_gem_status), "Copied reply (%d B)", n);
    } else if (c == 22) {
        char cbuf[256];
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
                            "No crashes recorded. Menue Test loest einen Absturz aus.");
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
            int32_t dy = y + h - 76;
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

    (void)mx; (void)my;
    fb_draw_text_scaled((uint32_t)cx, (uint32_t)(y + h - 22), COL_MUTED, 0, 1, 1, g_crash_status);
}

void apps_click_crash(int32_t x, int32_t y, int32_t w, int32_t h, int32_t mx, int32_t my)
{
    (void)h;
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

}

static void crash_command(int cmd)
{
    int i = cmd - C_XPF;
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
}

void apps_command(int win, int cmd)
{
    if (win == GUI_WIN_IDE) ide_command(cmd);
    else if (win == GUI_WIN_GEMINI) gemini_command(cmd);
    else if (win == GUI_WIN_CRASH) crash_command(cmd);
}

int apps_command_state(int win, int cmd)
{
    if (win == GUI_WIN_IDE) return ide_state(cmd);
    if (win == GUI_WIN_CRASH && cmd == C_XCLEAR) return crash_count() == 0 ? MB_OFF : 0;
    return 0;
}
