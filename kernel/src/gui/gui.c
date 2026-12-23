#include "gui/gui.h"
#include "gui/apps.h"
#include "gui/textpane.h"
#include "gui/menus.h"
#include "gui/deskicons.h"
#include "gui/uwin.h"

#include "cpu/power.h"
#include "cpu/rtc.h"
#include "cpu/smp.h"
#include "dev/cfg.h"
#include "dev/clip.h"
#include "dev/crash.h"
#include "dev/state.h"
#include "drivers/ahci.h"
#include "drivers/audio.h"
#include "drivers/fb.h"
#include "drivers/pci.h"
#include "drivers/ps2.h"
#include "drivers/serial.h"
#include "drivers/timer.h"
#include "drivers/xhci.h"
#include "fs/tar.h"
#include "fs/diskguard.h"
#include "fs/fileops.h"
#include "fs/usbvol.h"
#include "fs/fat32.h"
#include "fs/vfs.h"
#include "lib/kstring.h"
#include "lib/png.h"
#include "mm/heap.h"
#include "mm/pmm.h"
#include "net/net.h"
#include "proc/elf.h"
#include "proc/syscall.h"
#include "sched/sched.h"
#include "shell/shell.h"

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

extern const uint8_t embedded_marinios_logo[];
extern const uint64_t embedded_marinios_logo_size;

#define TOPBAR_H    28
#define DOCK_H      50
#define DOCK_MARGIN 8
#define TITLEBAR_H  30

#define COL_TEXT        0xE2E8F0
#define COL_MUTED       0x94A3B8
#define COL_GREEN       0x34D399
#define COL_WARN        0xFBBF24
#define COL_RED         0xEF4444
#define COL_BTN_BG      0x1E3250
#define COL_BTN_HOVER   0x2563EB

typedef struct {
    const char *name;
    uint32_t accent;
    uint32_t title_act;
    uint32_t title_inact;
    uint32_t win_bg;
    uint32_t win_border;
    uint32_t glass_bar;
} UiTheme;

static const UiTheme g_themes[3] = {
    { "Aurora",   0x38BDF8, 0x1E3A8A, 0x162033, 0x0E1628, 0x2A3F5F, 0x091122 },
    { "Neon",     0xF472B6, 0x831843, 0x1E1633, 0x120E24, 0x4C296E, 0x0E091E },
    { "Obsidian", 0xFBBF24, 0x78350F, 0x1C1B22, 0x12131A, 0x3D3A47, 0x0D0E14 }
};
static int g_theme_id = 0;

static inline uint32_t th_accent(void)     { return g_themes[g_theme_id].accent; }
static inline uint32_t th_title_act(void)  { return g_themes[g_theme_id].title_act; }
static inline uint32_t th_title_in(void)   { return g_themes[g_theme_id].title_inact; }
static inline uint32_t th_win_bg(void)     { return g_themes[g_theme_id].win_bg; }
static inline uint32_t th_win_border(void) { return g_themes[g_theme_id].win_border; }
static inline uint32_t th_glass_bar(void)  { return g_themes[g_theme_id].glass_bar; }

typedef enum {
    WIN_TERM = GUI_WIN_TERM,
    WIN_SYSMON = GUI_WIN_SYSMON,
    WIN_FILES = GUI_WIN_FILES,
    WIN_NOTES = GUI_WIN_NOTES,
    WIN_HW = GUI_WIN_HW,
    WIN_IDE = GUI_WIN_IDE,
    WIN_BROWSER = GUI_WIN_BROWSER,
    WIN_GEMINI = GUI_WIN_GEMINI,
    WIN_CRASH = GUI_WIN_CRASH,
    WIN_COUNT = GUI_WIN_COUNT
} WindowId;

typedef struct {
    int32_t x, y, w, h;
    int open;
    const char *title;
    int minimized;
    int maximized;
    int32_t rx, ry, rw, rh;
} GuiWindow;

#define TERM_MAX_LINES  128
#define TERM_LINE_CAP   192
#define INPUT_CAP       128
#define CMD_HIST_MAX    12
#define NOTES_MAX       (256 * 1024)
#define PATH_CAP        256
#define MON_HIST_N      48

static uint8_t  g_ram_hist[MON_HIST_N];
static uint8_t  g_heap_hist[MON_HIST_N];
static int      g_mon_hist_cnt = 0;
static uint64_t g_mon_last_tick = 0;

static uint64_t g_scr_w = 1280;
static uint64_t g_scr_h = 800;
static uint32_t *g_logo_argb;
static uint32_t g_logo_w;
static uint32_t g_logo_h;

static void save_os_cfg(void) {
    OsConfig cfg;
    cfg.theme_id = g_theme_id;
    cfg.keymap_id = (int)ps2_get_keymap();
    cfg.disp_w = (uint32_t)g_scr_w;
    cfg.disp_h = (uint32_t)g_scr_h;
    (void)cfg_save(&cfg);
}

static char g_cpu_brand[64];
static char g_cpu_vendor[24];

#define TOTAL_WINS (WIN_COUNT + MAX_USER_WINS)

static GuiWindow g_wins[WIN_COUNT];
static int g_zorder[TOTAL_WINS] = {
    WIN_CRASH, WIN_GEMINI, WIN_BROWSER, WIN_IDE, WIN_HW, WIN_FILES, WIN_NOTES, WIN_SYSMON, WIN_TERM,
    WIN_COUNT + 0, WIN_COUNT + 1, WIN_COUNT + 2, WIN_COUNT + 3,
    WIN_COUNT + 4, WIN_COUNT + 5, WIN_COUNT + 6, WIN_COUNT + 7
};
static uint32_t g_uwin_known_pid[MAX_USER_WINS];
static uint32_t g_sel_pid = 1;
static int g_start_menu_open = 0;

/* Drag & Resize state */
static int g_drag_win = -1;
static int g_resize_win = -1;
static int g_resize_edge = 0;                      /* EDGE_* that are being pulled */
static int32_t g_rz_mx, g_rz_my, g_rz_x, g_rz_y, g_rz_w, g_rz_h; /* where it began */
static int32_t g_drag_off_x = 0;
static int32_t g_drag_off_y = 0;

/* Terminal state */
static char g_term_lines[TERM_MAX_LINES][TERM_LINE_CAP];
static int g_term_line_count = 0;
static int g_term_scroll = 0;
static char g_term_input[INPUT_CAP];
static int g_term_input_len = 0;
static char g_cmd_hist[CMD_HIST_MAX][INPUT_CAP];
static int g_cmd_hist_count = 0;
static int g_cmd_hist_pos = 0;
static ShellState g_shell;

/* File Explorer state */
static char g_files_cwd[PATH_CAP] = "/";
static int  g_files_scroll = 0;
static int  g_files_sel = -1;
static char g_files_status[160] = "Klick wählt aus, zweiter Klick öffnet";
static int  g_files_edit_mode = 0; /* 0=none, 1=mkdir, 2=rename, 3=confirm delete */
static char g_files_input[96] = "";
static char g_files_delete_path[PATH_CAP] = "";
/* Listing kept in memory: a stick must not be read again for every picture */
static VfsItem  g_fitems[VFS_LIST_MAX];
static int      g_fcount = 0;
static char     g_fdir[PATH_CAP] = "";
static uint32_t g_fchange = 0;

/* Text editor state */
static char   g_notes_path[PATH_CAP] = "/home/notes.txt";
static TextEd g_notes;
static char   g_notes_status[96] = "Ready";
static char   g_notes_ask[PATH_CAP] = ""; /* file that waits for the second click */

/* Terminal: rows on screen and the text marked in them */
static char     g_tv_buf[64][TERM_LINE_CAP];
static uint32_t g_tv_col[64];
static int      g_tv_start = 0, g_tv_end = 0;          /* rows shown, counted from the oldest */
static int      g_ts_on = 0, g_ts_drag = 0;            /* something is marked / being marked */
static int      g_ts_r0, g_ts_c0, g_ts_r1, g_ts_c1;    /* from (row, column) to (row, column) */

/* Right-click menu and messages */
static int      g_ctx_open = 0, g_ctx_win = -1;
static int32_t  g_ctx_x, g_ctx_y;
static char     g_toast[160] = "";
static uint64_t g_toast_until = 0;

static void show_toast(const char *msg) {
    kstrncpy(g_toast, msg, sizeof(g_toast));
    g_toast_until = timer_uptime_ms() + 7000;
}

static int point_in_rect(int32_t px, int32_t py, int32_t rx, int32_t ry, int32_t rw, int32_t rh) {
    return px >= rx && px < (rx + rw) && py >= ry && py < (ry + rh);
}

static void term_append_char(char c) {
    g_ts_on = 0; /* the rows move, so the marking would point at other text */
    g_term_scroll = 0;
    if (g_term_line_count == 0) {
        g_term_lines[0][0] = '\0';
        g_term_line_count = 1;
    }
    if (c == '\r') return;
    if (c == '\n') {
        if (g_term_line_count < TERM_MAX_LINES) {
            g_term_lines[g_term_line_count][0] = '\0';
            g_term_line_count++;
        } else {
            for (int i = 1; i < TERM_MAX_LINES; i++) {
                kmemcpy(g_term_lines[i - 1], g_term_lines[i], TERM_LINE_CAP);
            }
            g_term_lines[TERM_MAX_LINES - 1][0] = '\0';
        }
        return;
    }
    int idx = g_term_line_count - 1;
    size_t len = kstrlen(g_term_lines[idx]);
    if (len + 1 >= TERM_LINE_CAP) {
        term_append_char('\n');
        idx = g_term_line_count - 1;
        len = 0;
    }
    g_term_lines[idx][len] = c;
    g_term_lines[idx][len + 1] = '\0';
}

static void term_append_str(const char *s, void *ctx) {
    (void)ctx;
    if (!s) return;
    while (*s) term_append_char(*s++);
}

static int win_is_open(int id) {
    if (id < 0 || id >= TOTAL_WINS) return 0;
    if (id < WIN_COUNT) return g_wins[id].open && !g_wins[id].minimized;
    UserWinSlot *uw = uwin_get_slot(id - WIN_COUNT);
    return (uw && uw->active && !uw->minimized);
}

static void win_get_rect(int id, int32_t *x, int32_t *y, int32_t *w, int32_t *h, const char **title) {
    if (id < WIN_COUNT) {
        *x = g_wins[id].x; *y = g_wins[id].y;
        *w = g_wins[id].w; *h = g_wins[id].h;
        if (title) *title = g_wins[id].title;
    } else {
        UserWinSlot *uw = uwin_get_slot(id - WIN_COUNT);
        *x = uw->x; *y = uw->y;
        *w = uw->vw + 4; *h = uw->vh + TITLEBAR_H + 2;
        if (title) *title = uw->title;
    }
}

static void focus_window(int id) {
    if (id < 0 || id >= TOTAL_WINS) return;
    if (id < WIN_COUNT) {
        g_wins[id].open = 1;
        g_wins[id].minimized = 0;
    } else {
        UserWinSlot *uw = uwin_get_slot(id - WIN_COUNT);
        if (uw) uw->minimized = 0;
    }
    int pos = -1;
    for (int i = 0; i < TOTAL_WINS; i++) {
        if (g_zorder[i] == id) { pos = i; break; }
    }
    if (pos >= 0) {
        for (int i = pos; i < TOTAL_WINS - 1; i++) g_zorder[i] = g_zorder[i + 1];
        g_zorder[TOTAL_WINS - 1] = id;
    }
}

/* The web browser is a Ring-3 program; the simple built-in viewer is only a fallback */
static void launch_browser(const char *url) {
    const char *av[2] = { "/bin/browser.elf", url };
    int pid = (url && url[0]) ? elf_exec_args(av[0], "browser", 2, av) : elf_exec(av[0], "browser");
    if (pid > 0) return;
    if (url && url[0]) apps_browser_open(url);
    focus_window(WIN_BROWSER);
}

static int top_window(void) {
    for (int i = TOTAL_WINS - 1; i >= 0; i--) {
        int id = g_zorder[i];
        if (win_is_open(id)) return id;
    }
    return -1;
}

static void full_area(int32_t *x, int32_t *y, int32_t *w, int32_t *h) {
    *x = 8;
    *y = TOPBAR_H + 6;
    *w = (int32_t)g_scr_w - 16;
    *h = (int32_t)g_scr_h - TOPBAR_H - DOCK_H - DOCK_MARGIN - 12;
}

static int is_maximized(int id) {
    if (id < WIN_COUNT) return g_wins[id].maximized;
    UserWinSlot *uw = uwin_get_slot(id - WIN_COUNT);
    return uw && uw->maximized;
}

static void win_set_rect(int id, int32_t x, int32_t y, int32_t w, int32_t h) {
    if (id < WIN_COUNT) {
        g_wins[id].x = x; g_wins[id].y = y; g_wins[id].w = w; g_wins[id].h = h;
    } else {
        UserWinSlot *uw = uwin_get_slot(id - WIN_COUNT);
        if (!uw || !uw->active) return;
        uw->x = x; uw->y = y;
        uwin_set_view(id - WIN_COUNT, w - 4, h - TITLEBAR_H - 2);
    }
}

static void toggle_maximize(int id) {
    if (id < 0 || id >= TOTAL_WINS) return;
    int32_t x, y, w, h;
    win_get_rect(id, &x, &y, &w, &h, 0);
    int on = !is_maximized(id);
    if (id < WIN_COUNT) {
        GuiWindow *g = &g_wins[id];
        if (on) { g->rx = x; g->ry = y; g->rw = w; g->rh = h; full_area(&x, &y, &w, &h); }
        else if (g->rw > 0) { x = g->rx; y = g->ry; w = g->rw; h = g->rh; }
        g->maximized = on;
    } else {
        UserWinSlot *uw = uwin_get_slot(id - WIN_COUNT);
        if (!uw || !uw->active) return;
        if (on) { uw->rx = x; uw->ry = y; uw->rw = w; uw->rh = h; full_area(&x, &y, &w, &h); }
        else if (uw->rw > 0) { x = uw->rx; y = uw->ry; w = uw->rw; h = uw->rh; }
        uw->maximized = on;
    }
    win_set_rect(id, x, y, w, h);
}

/* ---- changing the size at every edge and corner ---- */
#define EDGE_L 1
#define EDGE_R 2
#define EDGE_T 4
#define EDGE_B 8
#define EDGE_OUT 4   /* the frame can be caught this far outside ... */
#define EDGE_IN  4   /* ... and inside */

static int edge_at(int id, int32_t mx, int32_t my) {
    int32_t x, y, w, h;
    if (is_maximized(id)) return 0;
    win_get_rect(id, &x, &y, &w, &h, 0);
    if (mx < x - EDGE_OUT || mx >= x + w + EDGE_OUT || my < y - EDGE_OUT || my >= y + h + EDGE_OUT) return 0;
    int e = 0;
    if (mx < x + EDGE_IN) e |= EDGE_L;
    if (mx >= x + w - EDGE_IN) e |= EDGE_R;
    if (my < y + EDGE_IN) e |= EDGE_T;
    if (my >= y + h - EDGE_IN) e |= EDGE_B;
    if (e) { /* near a corner both edges are meant */
        if ((e & (EDGE_L | EDGE_R)) && my < y + 16) e |= EDGE_T;
        if ((e & (EDGE_L | EDGE_R)) && my >= y + h - 16) e |= EDGE_B;
        if ((e & (EDGE_T | EDGE_B)) && mx < x + 16) e |= EDGE_L;
        if ((e & (EDGE_T | EDGE_B)) && mx >= x + w - 16) e |= EDGE_R;
    } else if (mx >= x + w - 14 && my >= y + h - 14 && id < WIN_COUNT) {
        e = EDGE_R | EDGE_B; /* the marked corner */
    }
    return e;
}

/* Topmost window whose edge is under the pointer; -1 = none */
static int resize_target(int32_t mx, int32_t my, int *edge) {
    for (int zi = TOTAL_WINS - 1; zi >= 0; --zi) {
        int id = g_zorder[zi];
        int32_t x, y, w, h;
        if (!win_is_open(id)) continue;
        *edge = edge_at(id, mx, my);
        if (*edge) return id;
        win_get_rect(id, &x, &y, &w, &h, 0);
        if (point_in_rect(mx, my, x, y, w, h)) break; /* covered by this window */
    }
    *edge = 0;
    return -1;
}

static int edge_cursor(int e) {
    if (e == (EDGE_L | EDGE_T) || e == (EDGE_R | EDGE_B)) return 3;
    if (e == (EDGE_R | EDGE_T) || e == (EDGE_L | EDGE_B)) return 4;
    if (e & (EDGE_L | EDGE_R)) return 1;
    return e ? 2 : 0;
}

static void resize_begin(int id, int edge, int32_t mx, int32_t my) {
    g_resize_win = id;
    g_resize_edge = edge;
    g_rz_mx = mx; g_rz_my = my;
    win_get_rect(id, &g_rz_x, &g_rz_y, &g_rz_w, &g_rz_h, 0);
}

static void resize_drag(int32_t mx, int32_t my) {
    int32_t min_w = 300, min_h = 180, x = g_rz_x, y = g_rz_y, w = g_rz_w, h = g_rz_h;
    int32_t dx = mx - g_rz_mx, dy = my - g_rz_my;
    if (g_resize_win >= WIN_COUNT) {
        UserWinSlot *uw = uwin_get_slot(g_resize_win - WIN_COUNT);
        if (!uw || !uw->active) return;
        min_w = uw->min_w + 4;
        min_h = uw->min_h + TITLEBAR_H + 2;
    }
    int32_t top = TOPBAR_H + 2, bottom = (int32_t)(g_scr_h - DOCK_H - DOCK_MARGIN - 4);
    if (g_resize_edge & EDGE_R) w += dx;
    if (g_resize_edge & EDGE_B) h += dy;
    if (g_resize_edge & EDGE_L) w -= dx;
    if (g_resize_edge & EDGE_T) h -= dy;
    if (w < min_w) w = min_w;
    if (h < min_h) h = min_h;
    if (g_resize_edge & EDGE_L) { x = g_rz_x + g_rz_w - w; if (x < 0) { w += x; x = 0; } }
    else if (x + w > (int32_t)g_scr_w) w = (int32_t)g_scr_w - x;
    if (g_resize_edge & EDGE_T) { y = g_rz_y + g_rz_h - h; if (y < top) { h -= top - y; y = top; } }
    else if (y + h > bottom) h = bottom - y;
    if (w < min_w || h < min_h) return;
    win_set_rect(g_resize_win, x, y, w, h);
}

static void notes_load_file(const char *path) {
    const void *data = NULL;
    size_t size = 0;
    if (te_dirty(&g_notes) && kstrcmp(g_notes_ask, path) != 0) {
        kstrncpy(g_notes_ask, path, sizeof(g_notes_ask));
        kstrncpy(g_notes_status, "Nicht gespeichert! Erst Save - oder nochmal öffnen zum Verwerfen", sizeof(g_notes_status));
        return;
    }
    g_notes_ask[0] = '\0';
    if (vfs_read_file(path, &data, &size) == 0 && (data || size == 0)) {
        if (size > NOTES_MAX || !te_set(&g_notes, data ? (const char *)data : "", (int)size)) {
            ksnprintf(g_notes_status, sizeof(g_notes_status), "Datei zu groß (ueber %d KB)", NOTES_MAX / 1024);
            return;
        }
        ksnprintf(g_notes_status, sizeof(g_notes_status), "Loaded (%llu B)", (unsigned long long)size);
    } else {
        (void)te_set(&g_notes, "", 0);
        kstrncpy(g_notes_status, "New file", sizeof(g_notes_status));
    }
    kstrncpy(g_notes_path, path, sizeof(g_notes_path));
}

static void notes_save(void) {
    size_t n = 0;
    char *out = te_export(&g_notes, &n);
    int rc = out ? vfs_write_file(g_notes_path, out, n) : -1;
    if (out) kfree(out);
    if (rc != 0) {
        kstrncpy(g_notes_status, "NICHT gespeichert (voll, schreibgeschützt oder Stick entfernt?)", sizeof(g_notes_status));
        return;
    }
    te_mark_saved(&g_notes);
    int sata = kstrncmp(g_notes_path, "/home/", 6) == 0 && ahci_is_ready() && ahci_vfs_sync() == 0;
    ksnprintf(g_notes_status, sizeof(g_notes_status), "Saved%s (%d B)", sata ? " + SATA" : "", (int)n);
}

static void notes_key(char c) {
    if ((uint8_t)c == PS2_CTRL_S) { notes_save(); return; }
    if (tp_clip_key(&g_notes, c, g_notes_status, sizeof(g_notes_status))) return;
    if (!te_key(&g_notes, (uint8_t)c)) return;
    if (g_notes.full) kstrncpy(g_notes_status, "Kein Platz mehr", sizeof(g_notes_status));
}

static void shell_open_cb(const char *app, const char *arg, void *ctx) {
    (void)ctx;
    if (kstrcmp(app, "clear") == 0) {
        g_term_line_count = 1;
        g_term_lines[0][0] = '\0';
    } else if (kstrcmp(app, "files") == 0) {
        if (arg && arg[0]) kstrncpy(g_files_cwd, arg, sizeof(g_files_cwd));
        g_files_scroll = 0;
        focus_window(WIN_FILES);
    } else if (kstrcmp(app, "sysmon") == 0) {
        focus_window(WIN_SYSMON);
    } else if (kstrcmp(app, "notes") == 0) {
        if (arg && arg[0]) notes_load_file(arg);
        focus_window(WIN_NOTES);
    } else if (kstrcmp(app, "hw") == 0) {
        focus_window(WIN_HW);
    } else if (kstrcmp(app, "ide") == 0) {
        if (arg && arg[0]) apps_ide_load(arg);
        focus_window(WIN_IDE);
    } else if (kstrcmp(app, "browser") == 0) {
        launch_browser(arg);
    } else if (kstrcmp(app, "gemini") == 0) {
        if (arg && arg[0]) apps_gemini_ask_ctx(arg, 0);
        focus_window(WIN_GEMINI);
    } else if (kstrcmp(app, "crash") == 0) {
        focus_window(WIN_CRASH);
    } else if (kstrcmp(app, "writer") == 0) {
        if (arg && arg[0]) {
            const char *av[2] = { "/bin/writer.elf", arg };
            (void)elf_exec_args("/bin/writer.elf", "writer", 2, av);
        } else {
            (void)elf_exec("/bin/writer.elf", "writer");
        }
    } else if (kstrcmp(app, "htmled") == 0) {
        if (arg && arg[0]) {
            const char *av[2] = { "/bin/htmled.elf", arg };
            (void)elf_exec_args("/bin/htmled.elf", "htmled", 2, av);
        } else {
            (void)elf_exec("/bin/htmled.elf", "htmled");
        }
    } else if (kstrcmp(app, "paint") == 0) {
        if (arg && arg[0]) {
            const char *av[2] = { "/bin/paint.elf", arg };
            (void)elf_exec_args("/bin/paint.elf", "paint", 2, av);
        } else {
            (void)elf_exec("/bin/paint.elf", "paint");
        }
    } else if (kstrcmp(app, "viewer") == 0) {
        if (arg && arg[0]) {
            const char *av[2] = { "/bin/viewer.elf", arg };
            (void)elf_exec_args("/bin/viewer.elf", "viewer", 2, av);
        } else {
            (void)elf_exec("/bin/viewer.elf", "viewer");
        }
    } else if (kstrcmp(app, "calc") == 0) {
        (void)elf_exec("/bin/calc.elf", "calc");
    } else if (kstrcmp(app, "ray3d") == 0) {
        (void)elf_exec("/bin/ray3d.elf", "ray3d");
    } else if (kstrcmp(app, "terminal") == 0) {
        focus_window(WIN_TERM);
    }
}

static void apps_term_log_cb(const char *msg) {
    term_append_str(msg, NULL);
}

static void launch_elf_and_report(const char *path, const char *name) {
    char msg[96];
    int pid = elf_exec(path, name);
    focus_window(WIN_TERM);
    if (pid >= 0) {
        ksnprintf(msg, sizeof(msg), "[GUI] Launched %s (PID %d, Ring 3)\n", path, pid);
    } else {
        ksnprintf(msg, sizeof(msg), "[GUI] Failed to launch %s\n", path);
    }
    term_append_str(msg, NULL);
}

static void draw_button(int32_t x, int32_t y, int32_t w, int32_t h,
                        const char *label, uint32_t bg, uint32_t border, uint32_t fg) {
    fb_fill_round_rect(x, y, w, h, 5, bg);
    fb_draw_round_rect(x, y, w, h, 5, border);
    int32_t tw = (int32_t)kstrlen(label) * 8;
    int32_t tx = x + (w - tw) / 2;
    int32_t ty = y + (h - 8) / 2;
    if (tx < x + 2) tx = x + 2;
    fb_draw_text_scaled((uint32_t)tx, (uint32_t)ty, fg, bg, 1, 1, label);
}

/* Crisp custom pixel-art / geometric icons (drawn inside 28x28 tile at x,y) */
typedef enum {
    ICO_TERM = 0, ICO_PY, ICO_PLAYER, ICO_FILES, ICO_NOTES,
    ICO_IDE, ICO_BROWSER, ICO_GEMINI, ICO_SYSMON, ICO_HW,
    ICO_GAMES, ICO_CRASH, ICO_WRITER, ICO_HTML,
    ICO_CALC, ICO_PAINT, ICO_VIEWER, ICO_RAY3D
} IconKind;

static void draw_app_icon(int32_t x, int32_t y, IconKind kind, uint32_t accent) {
    fb_fill_round_rect(x, y, 28, 28, 7, 0x16243D);
    fb_draw_round_rect(x, y, 28, 28, 7, accent);
    switch (kind) {
    case ICO_TERM:
        fb_draw_line(x + 7, y + 9, x + 12, y + 14, 0x38BDF8);
        fb_draw_line(x + 12, y + 14, x + 7, y + 19, 0x38BDF8);
        fb_fill_rect((uint32_t)(x + 15), (uint32_t)(y + 18), 7, 2, 0x4ADE80);
        break;
    case ICO_PY:
        fb_fill_round_rect(x + 6, y + 6, 10, 8, 3, 0x38BDF8);
        fb_fill_round_rect(x + 12, y + 14, 10, 8, 3, 0xFACC15);
        fb_fill_rect((uint32_t)(x + 8), (uint32_t)(y + 8), 2, 2, 0x0F172A);
        fb_fill_rect((uint32_t)(x + 18), (uint32_t)(y + 18), 2, 2, 0x0F172A);
        break;
    case ICO_PLAYER:
        fb_fill_circle(x + 10, y + 19, 3, 0xF472B6);
        fb_fill_circle(x + 19, y + 17, 3, 0xF472B6);
        fb_fill_rect((uint32_t)(x + 12), (uint32_t)(y + 8), 2, 11, 0xF472B6);
        fb_fill_rect((uint32_t)(x + 21), (uint32_t)(y + 6), 2, 11, 0xF472B6);
        fb_fill_rect((uint32_t)(x + 12), (uint32_t)(y + 6), 11, 3, 0x38BDF8);
        break;
    case ICO_FILES:
        fb_fill_rect((uint32_t)(x + 6), (uint32_t)(y + 8), 7, 3, 0xFBBF24);
        fb_fill_round_rect(x + 6, y + 10, 16, 11, 2, 0xF59E0B);
        break;
    case ICO_NOTES:
        fb_fill_round_rect(x + 7, y + 6, 14, 16, 2, 0xA78BFA);
        fb_fill_rect((uint32_t)(x + 10), (uint32_t)(y + 10), 8, 2, 0x0F172A);
        fb_fill_rect((uint32_t)(x + 10), (uint32_t)(y + 14), 8, 2, 0x0F172A);
        fb_fill_rect((uint32_t)(x + 10), (uint32_t)(y + 18), 5, 2, 0x0F172A);
        break;
    case ICO_IDE:
        fb_draw_text_scaled((uint32_t)(x + 6), (uint32_t)(y + 10), 0x60A5FA, 0, 1, 1, "{}");
        break;
    case ICO_BROWSER:
        fb_fill_circle(x + 14, y + 14, 8, 0x0D9488);
        fb_draw_line(x + 6, y + 14, x + 22, y + 14, 0x99F6E4);
        fb_draw_line(x + 14, y + 6, x + 14, y + 22, 0x99F6E4);
        break;
    case ICO_GEMINI:
        fb_draw_line(x + 14, y + 5, x + 14, y + 23, 0xC084FC);
        fb_draw_line(x + 5, y + 14, x + 23, y + 14, 0xC084FC);
        fb_fill_circle(x + 14, y + 14, 4, 0xE879F9);
        break;
    case ICO_SYSMON:
        fb_draw_line(x + 5, y + 16, x + 10, y + 16, 0x34D399);
        fb_draw_line(x + 10, y + 16, x + 13, y + 8, 0x34D399);
        fb_draw_line(x + 13, y + 8, x + 17, y + 20, 0x34D399);
        fb_draw_line(x + 17, y + 20, x + 20, y + 13, 0x34D399);
        fb_draw_line(x + 20, y + 13, x + 23, y + 13, 0x34D399);
        break;
    case ICO_HW:
        fb_fill_rect((uint32_t)(x + 6), (uint32_t)(y + 7), 16, 11, 0x38BDF8);
        fb_fill_rect((uint32_t)(x + 8), (uint32_t)(y + 9), 12, 7, 0x0F172A);
        fb_fill_rect((uint32_t)(x + 11), (uint32_t)(y + 19), 6, 3, 0x94A3B8);
        break;
    case ICO_GAMES:
        fb_fill_round_rect(x + 5, y + 9, 18, 11, 4, 0x22C55E);
        fb_fill_rect((uint32_t)(x + 8), (uint32_t)(y + 13), 4, 2, 0x0F172A);
        fb_fill_rect((uint32_t)(x + 9), (uint32_t)(y + 12), 2, 4, 0x0F172A);
        fb_fill_rect((uint32_t)(x + 18), (uint32_t)(y + 12), 2, 2, 0xFACC15);
        fb_fill_rect((uint32_t)(x + 16), (uint32_t)(y + 15), 2, 2, 0xEF4444);
        break;
    case ICO_CRASH:
        fb_fill_round_rect(x + 8, y + 6, 12, 16, 3, 0xEF4444);
        fb_fill_rect((uint32_t)(x + 13), (uint32_t)(y + 9), 2, 6, 0xFFFFFF);
        fb_fill_rect((uint32_t)(x + 13), (uint32_t)(y + 17), 2, 2, 0xFFFFFF);
        break;
    case ICO_WRITER:
        fb_fill_round_rect(x + 6, y + 5, 16, 18, 2, 0xF8FAFC);
        fb_fill_rect((uint32_t)(x + 9), (uint32_t)(y + 8), 10, 3, 0x2563EB);
        fb_fill_rect((uint32_t)(x + 9), (uint32_t)(y + 13), 10, 2, 0x64748B);
        fb_fill_rect((uint32_t)(x + 9), (uint32_t)(y + 17), 7, 2, 0x64748B);
        break;
    case ICO_HTML:
        fb_draw_line(x + 10, y + 9, x + 6, y + 14, 0x38BDF8);
        fb_draw_line(x + 6, y + 14, x + 10, y + 19, 0x38BDF8);
        fb_draw_line(x + 15, y + 8, x + 13, y + 20, 0xFBBF24);
        fb_draw_line(x + 18, y + 9, x + 22, y + 14, 0x38BDF8);
        fb_draw_line(x + 22, y + 14, x + 18, y + 19, 0x38BDF8);
        break;
    case ICO_CALC:
        fb_fill_round_rect(x + 7, y + 5, 14, 18, 2, 0x1E293B);
        fb_fill_rect((uint32_t)(x + 9), (uint32_t)(y + 7), 10, 4, 0x38BDF8);
        fb_fill_rect((uint32_t)(x + 9), (uint32_t)(y + 13), 4, 3, 0x94A3B8);
        fb_fill_rect((uint32_t)(x + 15), (uint32_t)(y + 13), 4, 3, 0x94A3B8);
        fb_fill_rect((uint32_t)(x + 9), (uint32_t)(y + 18), 4, 3, 0x94A3B8);
        fb_fill_rect((uint32_t)(x + 15), (uint32_t)(y + 18), 4, 3, 0x34D399);
        break;
    case ICO_PAINT:
        fb_fill_circle(x + 14, y + 14, 8, 0xF472B6);
        fb_fill_circle(x + 11, y + 11, 2, 0xFACC15);
        fb_fill_circle(x + 17, y + 11, 2, 0x38BDF8);
        fb_fill_circle(x + 14, y + 17, 2, 0x4ADE80);
        break;
    case ICO_VIEWER:
        fb_fill_round_rect(x + 5, y + 6, 18, 16, 2, 0x0F172A);
        fb_fill_circle(x + 10, y + 11, 2, 0xFACC15);
        fb_draw_line(x + 7, y + 19, x + 13, y + 13, 0x38BDF8);
        fb_draw_line(x + 13, y + 13, x + 20, y + 19, 0x2DD4BF);
        break;
    case ICO_RAY3D:
        fb_draw_round_rect(x + 6, y + 6, 16, 16, 2, 0xFBBF24);
        fb_draw_line(x + 6, y + 6, x + 11, y + 11, 0x38BDF8);
        fb_draw_line(x + 22, y + 6, x + 17, y + 11, 0x38BDF8);
        fb_draw_line(x + 6, y + 22, x + 11, y + 17, 0x38BDF8);
        fb_draw_line(x + 22, y + 22, x + 17, y + 17, 0x38BDF8);
        fb_draw_rect(11 + (uint32_t)x, 11 + (uint32_t)y, 6, 6, 0xF472B6);
        break;
    }
}

typedef struct {
    const char *label;
    IconKind    icon;
    uint32_t    accent;
    int         action; /* 0..8 WIN_*, 10..18 Ring-3 apps */
} DockItem;

static const DockItem g_dock[17] = {
    { "Terminal", ICO_TERM,    0x38BDF8, WIN_TERM },
    { "Python 3", ICO_PY,      0x38BDF8, 10 },
    { "Player",   ICO_PLAYER,  0xF472B6, 11 },
    { "Studio",   ICO_PLAYER,  0xA78BFA, 19 },
    { "Writer",   ICO_WRITER,  0x60A5FA, 13 },
    { "HTML",     ICO_HTML,    0x38BDF8, 14 },
    { "Paint",    ICO_PAINT,   0xF472B6, 16 },
    { "Viewer",   ICO_VIEWER,  0x2DD4BF, 17 },
    { "Calc",     ICO_CALC,    0x34D399, 15 },
    { "Files",    ICO_FILES,   0xFBBF24, WIN_FILES },
    { "Editor",   ICO_NOTES,   0xA78BFA, WIN_NOTES },
    { "C-IDE",    ICO_IDE,     0x60A5FA, WIN_IDE },
    { "Browser",  ICO_BROWSER, 0x2DD4BF, WIN_BROWSER },
    { "Gemini",   ICO_GEMINI,  0xC084FC, WIN_GEMINI },
    { "Prism3D",  ICO_RAY3D,   0xFBBF24, 18 },
    { "TaskMgr",  ICO_SYSMON,  0x34D399, WIN_SYSMON },
    { "Display",  ICO_HW,      0x60A5FA, WIN_HW }
};

typedef struct {
    const char *key;      /* "app:key" in the icon list */
    const char *label;
    IconKind    icon;
    uint32_t    accent;
    int         action;   /* 0..8 WIN_*, 10.. programs */
} AppDef;

#define APP_N 22
static const AppDef g_apps[APP_N] = {
    { "terminal", "Terminal",     ICO_TERM,    0x38BDF8, WIN_TERM },
    { "python",   "Python 3",     ICO_PY,      0x38BDF8, 10 },
    { "player",   "Media Player", ICO_PLAYER,  0xF472B6, 11 },
    { "writer",   "Writer",       ICO_WRITER,  0x60A5FA, 13 },
    { "html",     "HTML Studio",  ICO_HTML,    0x38BDF8, 14 },
    { "paint",    "Paint Studio", ICO_PAINT,   0xF472B6, 16 },
    { "viewer",   "Image Viewer", ICO_VIEWER,  0x2DD4BF, 17 },
    { "calc",     "Calculator",   ICO_CALC,    0x34D399, 15 },
    { "ide",      "C-IDE",        ICO_IDE,     0x60A5FA, WIN_IDE },
    { "browser",  "Web Browser",  ICO_BROWSER, 0x2DD4BF, WIN_BROWSER },
    { "gemini",   "Gemini AI",    ICO_GEMINI,  0xC084FC, WIN_GEMINI },
    { "editor",   "Text Editor",  ICO_NOTES,   0xA78BFA, WIN_NOTES },
    { "files",    "Files",        ICO_FILES,   0xFBBF24, WIN_FILES },
    { "tasks",    "Task Manager", ICO_SYSMON,  0x34D399, WIN_SYSMON },
    { "display",  "Display & HW", ICO_HW,      0x60A5FA, WIN_HW },
    { "crash",    "Crash Mgr",    ICO_CRASH,   0xEF4444, WIN_CRASH },
    { "studio",   "Audio Studio", ICO_PLAYER,  0xA78BFA, 19 },
    { "ray3d",    "Prism 3D",     ICO_RAY3D,   0xFBBF24, 18 },
    { "snake",    "Snake",        ICO_GAMES,   0x4ADE80, 12 },
    { "tetris",   "Tetris",       ICO_GAMES,   0x38BDF8, 20 },
    { "pong",     "Pong",         ICO_GAMES,   0xF472B6, 21 },
    { "breakout", "Breakout",     ICO_GAMES,   0xFBBF24, 22 }
};

static void launch_action(int act, int toggle) {
    static const char *const progs[13][2] = {
        { 0, 0 }, { "/bin/player.elf", "player" }, { "/bin/snake.elf", "snake" }, { "/bin/writer.elf", "writer" },
        { "/bin/htmled.elf", "htmled" }, { "/bin/calc.elf", "calc" }, { "/bin/paint.elf", "paint" }, { "/bin/viewer.elf", "viewer" },
        { "/bin/ray3d.elf", "ray3d" }, { "/bin/studio.elf", "studio" }, { "/bin/tetris.elf", "tetris" }, { "/bin/pong.elf", "pong" },
        { "/bin/breakout.elf", "breakout" }
    };
    if (act == WIN_BROWSER) launch_browser(0);
    else if (act < WIN_COUNT) {
        if (toggle && g_wins[act].open && !g_wins[act].minimized && top_window() == act) g_wins[act].minimized = 1;
        else focus_window(act);
    } else if (act == 10) { focus_window(WIN_TERM); shell_exec(&g_shell, "py"); }
    else if (act >= 11 && act <= 22) (void)elf_exec(progs[act - 10][0], progs[act - 10][1]);
}

static void draw_logo_span(int32_t x, int32_t y, uint32_t width, uint32_t argb) {
    fb_fill_rect_alpha(x, y, (int32_t)width, 1, argb & 0xFFFFFFu, (uint8_t)(argb >> 24));
}

static void draw_marinios_logo(int32_t x, int32_t y, int32_t size) {
    if (!g_logo_argb || g_logo_w == 0 || g_logo_h == 0 || size <= 0) return;
    for (int32_t yy = 0; yy < size; ++yy) {
        int32_t dy = y + yy;
        if (dy < 0 || (uint64_t)dy >= g_scr_h) continue;
        int32_t sy = (yy * (int32_t)g_logo_h) / size;
        const uint32_t *row = g_logo_argb + (size_t)sy * g_logo_w;
        int32_t run_x = 0;
        uint32_t run_w = 0;
        uint32_t run_col = 0;
        for (int32_t xx = 0; xx < size; ++xx) {
            int32_t dx = x + xx;
            if (dx < 0 || (uint64_t)dx >= g_scr_w) {
                if (run_w > 0) { draw_logo_span(run_x, dy, run_w, run_col); run_w = 0; }
                continue;
            }
            int32_t sx = (xx * (int32_t)g_logo_w) / size;
            uint32_t pixel = row[sx];
            uint8_t a = (uint8_t)(pixel >> 24);
            if (a > 0) {
                if (run_w > 0 && pixel == run_col) {
                    ++run_w;
                } else {
                    if (run_w > 0) draw_logo_span(run_x, dy, run_w, run_col);
                    run_x = dx;
                    run_w = 1u;
                    run_col = pixel;
                }
            } else if (run_w > 0) {
                draw_logo_span(run_x, dy, run_w, run_col);
                run_w = 0;
            }
        }
        if (run_w > 0) draw_logo_span(run_x, dy, run_w, run_col);
    }
}

/* ---- icons on the desktop ---- */
#define DESK_CFG "/home/desktop.cfg"
static int     g_desk_snap = 1;
static int     g_di_press = -1, g_di_moving = 0;      /* icon under the held button */
static int32_t g_di_mx, g_di_my, g_di_dx, g_di_dy;

static int ends_with(const char *s, const char *e) {
    size_t a = kstrlen(s), b = kstrlen(e);
    return a >= b && kstrcmp(s + a - b, e) == 0;
}

static const AppDef *find_app(const char *target) {
    if (kstrncmp(target, "app:", 4) != 0) return 0;
    for (int i = 0; i < APP_N; ++i) if (kstrcmp(g_apps[i].key, target + 4) == 0) return &g_apps[i];
    return 0;
}

static int is_web(const char *t) { return kstrncmp(t, "http://", 7) == 0 || kstrncmp(t, "https://", 8) == 0; }

static void icon_look(const char *t, IconKind *kind, uint32_t *accent) {
    const AppDef *a = find_app(t);
    if (a) { *kind = a->icon; *accent = a->accent; return; }
    static const struct { const char *ext; IconKind k; uint32_t c; } by_ext[] = {
        { ".c", ICO_IDE, 0x60A5FA }, { ".html", ICO_HTML, 0x38BDF8 }, { ".md", ICO_WRITER, 0x60A5FA }, { ".py", ICO_PY, 0x38BDF8 },
        { ".sh", ICO_TERM, 0x4ADE80 }, { ".elf", ICO_GAMES, 0x34D399 }, { ".wav", ICO_PLAYER, 0xF472B6 },
        { ".bmp", ICO_VIEWER, 0x2DD4BF }, { ".png", ICO_VIEWER, 0x2DD4BF }, { ".ppm", ICO_VIEWER, 0x2DD4BF }
    };
    *kind = ICO_NOTES; *accent = 0xA78BFA;
    if (is_web(t)) { *kind = ICO_BROWSER; *accent = 0x2DD4BF; return; }
    for (size_t i = 0; i < sizeof(by_ext) / sizeof(by_ext[0]); ++i)
        if (ends_with(t, by_ext[i].ext)) { *kind = by_ext[i].k; *accent = by_ext[i].c; return; }
    /* A folder has no dot in its last part; asking the disk for every picture would be slow */
    const char *n = t;
    for (const char *q = t; *q; ++q) if (*q == '/') n = q + 1;
    int dot = 0;
    for (; *n; ++n) if (*n == '.') dot = 1;
    if (!dot) { *kind = ICO_FILES; *accent = 0xFBBF24; }
}

static void draw_desk_icon(const DeskIcon *d, int32_t x, int32_t y, int hov) {
    IconKind k;
    uint32_t c;
    icon_look(d->target, &k, &c);
    if (hov) {
        fb_fill_round_rect_alpha(x + 4, y, DESK_CELL_W - 8, DESK_CELL_H - 6, 8, th_accent(), 55);
        fb_draw_round_rect(x + 4, y, DESK_CELL_W - 8, DESK_CELL_H - 6, 8, th_accent());
    }
    draw_app_icon(x + (DESK_CELL_W - 28) / 2, y + 6, k, c);
    /* Name in up to two lines of 11 letters */
    const char *s = d->label;
    for (int l = 0; l < 2 && *s; ++l) {
        char t[32];
        int n = 0, chars = 0, cut = 0;
        while (s[n] && chars < 11 && n < 28) { /* whole UTF-8 characters */
            if (s[n] == ' ') cut = n;
            ++n;
            while (((uint8_t)s[n] & 0xC0) == 0x80 && n < 28) ++n;
            ++chars;
        }
        if (l == 0 && s[n] && cut > 0) n = cut;
        kmemcpy(t, s, (size_t)n);
        t[n] = '\0';
        int w = 0;
        for (int q = 0; q < n; ++q) if (((uint8_t)t[q] & 0xC0) != 0x80) ++w;
        int32_t tx = x + (DESK_CELL_W - w * 8) / 2;
        fb_draw_text_scaled((uint32_t)(tx + 1), (uint32_t)(y + 43 + l * 12), 0x02050E, 0, 1, 1, t);
        fb_draw_text_scaled((uint32_t)tx, (uint32_t)(y + 42 + l * 12), COL_TEXT, 0, 1, 1, t);
        s += n;
        while (*s == ' ') ++s;
    }
}

static void draw_desk_icons(int32_t mx, int32_t my) {
    int hov = desk_hit(mx, my);
    for (int i = 0; i < DESK_MAX; ++i) {
        const DeskIcon *d = desk_get(i);
        if (d && !(g_di_moving && i == g_di_press)) draw_desk_icon(d, d->x, d->y, i == hov);
    }
}

static void desk_save(void) {
    size_t cap = DESK_MAX * (sizeof(DeskIcon) + 32);
    char *t = (char *)kmalloc(cap);
    if (!t) return;
    size_t n = desk_write(t, cap);
    (void)vfs_write_file(DESK_CFG, t, n);
    kfree(t);
}

static void desk_defaults(void) {
    static const char *const keys[8] = { "terminal", "files", "browser", "writer", "ide", "paint", "player", "calc" };
    desk_clear();
    for (int i = 0; i < 8; ++i)
        for (int k = 0; k < APP_N; ++k)
            if (kstrcmp(g_apps[k].key, keys[i]) == 0) {
                char t[24];
                ksnprintf(t, sizeof(t), "app:%s", keys[i]);
                (void)desk_add(g_apps[k].label, t, -1, -1);
            }
}

static void desk_area(void) {
    desk_set_area(8, TOPBAR_H + 8, (int32_t)g_scr_w - 16, (int32_t)g_scr_h - TOPBAR_H - DOCK_H - DOCK_MARGIN - 16);
}

static void desk_load(void) {
    const void *d = 0;
    size_t n = 0;
    desk_area();
    if (vfs_read_file(DESK_CFG, &d, &n) == 0 && d) (void)desk_read((const char *)d); /* files in memory end with 0 */
    else desk_defaults();
}

/* New icon for a program, file, folder or web address; returns 1 if it was added */
static int desk_new(const char *target, int32_t x, int32_t y) {
    const AppDef *a = find_app(target);
    char label[40];
    if (a) kstrncpy(label, a->label, sizeof(label));
    else if (is_web(target)) {
        const char *h = target;
        while (*h != ':') ++h;
        h += 3;
        if (kstrncmp(h, "www.", 4) == 0) h += 4;
        size_t k = 0;
        for (; *h && *h != '/' && k + 1 < sizeof(label); ++h) label[k++] = *h;
        label[k] = '\0';
    } else {
        const char *n = target;
        for (const char *q = target; *q; ++q) if (*q == '/' && q[1]) n = q + 1;
        kstrncpy(label, n, sizeof(label));
    }
    if (kstrlen(target) >= sizeof(((DeskIcon *)0)->target) || desk_add(label, target, x, y) < 0) {
        show_toast("Kein Platz für ein weiteres Symbol");
        return 0;
    }
    desk_save();
    return 1;
}

static void draw_desktop(int32_t mx, int32_t my) {
    fb_draw_wallpaper(g_theme_id);

    int32_t desktop_h = (int32_t)g_scr_h - TOPBAR_H - DOCK_H - DOCK_MARGIN;
    int32_t smaller = (int32_t)g_scr_w < desktop_h ? (int32_t)g_scr_w : desktop_h;
    int32_t logo_size = smaller * 45 / 100;
    int32_t bx = ((int32_t)g_scr_w - logo_size) / 2;
    int32_t by = TOPBAR_H + (desktop_h - logo_size) / 2;
    draw_marinios_logo(bx, by, logo_size);

    draw_desk_icons(mx, my);
}

/* Marked columns [a, b) of a row */
static int term_marked(int v, int *a, int *b) {
    int r0 = g_ts_r0, c0 = g_ts_c0, r1 = g_ts_r1, c1 = g_ts_c1;
    if (r1 < r0 || (r1 == r0 && c1 < c0)) { r0 = g_ts_r1; c0 = g_ts_c1; r1 = g_ts_r0; c1 = g_ts_c0; }
    if (!g_ts_on || v < r0 || v > r1) return 0;
    *a = (v == r0) ? c0 : 0;
    *b = (v == r1) ? c1 : (int)kstrlen(g_tv_buf[v % 64]) + 1;
    return 1;
}

static void term_mouse(const GuiWindow *w, int32_t mx, int32_t my, int phase) {
    if (phase == TP_UP) {
        g_ts_drag = 0;
        if (g_ts_r0 == g_ts_r1 && g_ts_c0 == g_ts_c1) g_ts_on = 0;
        return;
    }
    if (phase == TP_DRAG && !g_ts_drag) return;
    int32_t dx = mx - (w->x + 12) + 4, dy = my - (w->y + TITLEBAR_H + 4);
    int r = g_tv_start + (dy < 0 ? 0 : dy / 17), c = dx < 0 ? 0 : dx / 8;
    if (g_tv_end <= g_tv_start) return;
    if (r >= g_tv_end) { r = g_tv_end - 1; c = TERM_LINE_CAP; }
    int len = (int)kstrlen(g_tv_buf[r % 64]);
    if (c > len) c = len;
    if (phase == TP_DOWN) { g_ts_r0 = r; g_ts_c0 = c; g_ts_drag = 1; }
    g_ts_r1 = r; g_ts_c1 = c;
    g_ts_on = 1;
}

/* Copies the marked text; 0 = nothing is marked */
static int term_copy_marked(void) {
    if (!g_ts_on || (g_ts_r0 == g_ts_r1 && g_ts_c0 == g_ts_c1)) return 0;
    static char out[64 * (TERM_LINE_CAP + 1)];
    int n = 0, a, b;
    for (int v = g_tv_start; v < g_tv_end; ++v) {
        if (!term_marked(v, &a, &b)) continue;
        const char *row = g_tv_buf[v % 64];
        int len = (int)kstrlen(row);
        for (int i = a; i < b && i < len; ++i) out[n++] = row[i];
        if (b > len) out[n++] = '\n';
    }
    if (n > 0) (void)clip_set(out, (size_t)n);
    g_ts_on = 0;
    show_toast("Text aus dem Terminal kopiert");
    return 1;
}

static void draw_terminal_contents(const GuiWindow *w, int focused) {
    int32_t cx = w->x + 12;
    int32_t cy = w->y + TITLEBAR_H + 8;
    int32_t ch = w->h - TITLEBAR_H - 18;
    int max_rows = ch / 17;
    if (max_rows < 2) return;
    int max_cols = (w->w - 24) / 8;
    if (max_cols < 8) max_cols = 8;
    if (max_cols > TERM_LINE_CAP - 1) max_cols = TERM_LINE_CAP - 1;

    /* Wrap terminal history dynamically to current window width */
    char (*vis_buf)[TERM_LINE_CAP] = g_tv_buf;
    uint32_t *vis_col = g_tv_col;
    int total_vis = 0;

    int line_start = (g_term_line_count > 64) ? (g_term_line_count - 64) : 0;
    for (int i = line_start; i < g_term_line_count; ++i) {
        uint32_t col = COL_TEXT;
        if (kstrncmp(g_term_lines[i], "[Ring3", 6) == 0 || kstrncmp(g_term_lines[i], "Spawned", 7) == 0 ||
            kstrncmp(g_term_lines[i], "Launched", 8) == 0) {
            col = COL_GREEN;
        } else if (kstrncmp(g_term_lines[i], "root@", 5) == 0) {
            col = th_accent();
        }
        const char *s = g_term_lines[i];
        size_t len = kstrlen(s);
        if (len == 0) {
            int slot = total_vis % 64;
            vis_buf[slot][0] = '\0';
            vis_col[slot] = col;
            total_vis++;
        } else {
            for (size_t off = 0; off < len; off += (size_t)max_cols) {
                size_t chunk = len - off;
                if (chunk > (size_t)max_cols) chunk = (size_t)max_cols;
                int slot = total_vis % 64;
                kmemcpy(vis_buf[slot], s + off, chunk);
                vis_buf[slot][chunk] = '\0';
                vis_col[slot] = col;
                total_vis++;
            }
        }
    }

    int avail = (total_vis > 64) ? 64 : total_vis;
    int hist_rows = max_rows - 1;
    int max_scr = (avail > hist_rows) ? (avail - hist_rows) : 0;
    if (g_term_scroll > max_scr) g_term_scroll = max_scr;
    if (g_term_scroll < 0) g_term_scroll = 0;
    int vis_end = total_vis - g_term_scroll;
    int vis_start = (vis_end > hist_rows) ? (vis_end - hist_rows) : 0;

    g_tv_start = vis_start;
    g_tv_end = vis_end;

    int row = 0;
    for (int v = vis_start; v < vis_end && row < hist_rows; ++v, ++row) {
        int slot = v % 64;
        int a, b;
        if (term_marked(v, &a, &b)) {
            if (b > max_cols) b = max_cols;
            if (b > a) fb_fill_rect((uint32_t)(cx + a * 8), (uint32_t)(cy + row * 17 - 4), (uint32_t)((b - a) * 8), 17, 0x1E4A8A);
        }
        fb_draw_text_scaled((uint32_t)cx, (uint32_t)(cy + row * 17), vis_col[slot], 0, 1, 1, vis_buf[slot]);
    }
    if (g_term_scroll > 0) {
        char sc_s[24];
        ksnprintf(sc_s, sizeof(sc_s), "[SCROLL -%d]", g_term_scroll);
        fb_draw_text_scaled((uint32_t)(w->x + w->w - 110), (uint32_t)cy, COL_WARN, 0, 1, 1, sc_s);
    }

    char prompt[200];
    int blink = ((timer_ticks() / 40) % 2) == 0 && focused;
    uint32_t pcol = COL_GREEN;
    if (term_get_fg_pid() != 0) {
        ksnprintf(prompt, sizeof(prompt), "%s%s", g_term_input, blink ? "_" : "");
        pcol = COL_WARN;
    } else {
        ksnprintf(prompt, sizeof(prompt), "root@marinios:%s$ %s%s", g_shell.cwd, g_term_input, blink ? "_" : "");
    }
    size_t plen = kstrlen(prompt);
    const char *pshow = (plen > (size_t)max_cols) ? (prompt + plen - (size_t)max_cols) : prompt;
    fb_draw_text_scaled((uint32_t)cx, (uint32_t)(cy + hist_rows * 17), pcol, 0, 1, 1, pshow);
}

static const char *state_short(TaskState s) {
    switch (s) {
        case TASK_CREATED: return "CREATED";
        case TASK_READY: return "READY";
        case TASK_RUNNING: return "RUN";
        case TASK_BLOCKED: return "BLOCKED";
        case TASK_TERMINATING: return "TERM";
        case TASK_TERMINATED: return "TERM'D";
        default: return "-";
    }
}

static void draw_progress_bar(int32_t x, int32_t y, int32_t w, int32_t h,
                              uint64_t val, uint64_t max_val, uint32_t fill_col) {
    fb_fill_round_rect(x, y, w, h, 4, 0x09101E);
    fb_draw_round_rect(x, y, w, h, 4, th_win_border());
    if (max_val > 0 && w > 4) {
        uint64_t fw = ((uint64_t)(w - 4) * val) / max_val;
        if (fw > (uint64_t)(w - 4)) fw = (uint64_t)(w - 4);
        if (val > 0 && fw < 4) fw = 4;
        fb_fill_round_rect(x + 2, y + 2, (int32_t)fw, h - 4, 3, fill_col);
    }
}

static void draw_sysmon_contents(const GuiWindow *w, int32_t mx, int32_t my) {
    int32_t cx = w->x + 14;
    int32_t cy = w->y + TITLEBAR_H + 10;
    int32_t cw = w->w - 28;
    char line[96];

    ksnprintf(line, sizeof(line), "CPU: %.46s", g_cpu_brand[0] ? g_cpu_brand : g_cpu_vendor);
    fb_draw_text_scaled((uint32_t)cx, (uint32_t)cy, th_accent(), 0, 1, 1, line);
    cy += 18;

    uint64_t sec = timer_uptime_ms() / 1000ULL;
    ksnprintf(line, sizeof(line), "SMP:%u/%u CPU | RAMDisk:%d | Up:%llus (%llu t)",
              smp_online_count(), smp_cpu_count(),
              tar_ramdisk_files(), (unsigned long long)sec, (unsigned long long)timer_ticks());
    fb_draw_text_scaled((uint32_t)cx, (uint32_t)cy, COL_MUTED, 0, 1, 1, line);
    cy += 24;

    uint64_t total_mib = (pmm_total_pages() * PAGE_SIZE) / (1024ULL * 1024ULL);
    uint64_t used_mib = (pmm_used_pages_count() * PAGE_SIZE) / (1024ULL * 1024ULL);
    uint64_t free_mib = (pmm_free_pages_count() * PAGE_SIZE) / (1024ULL * 1024ULL);
    uint64_t pct_ram = total_mib ? (used_mib * 100ULL) / total_mib : 0;
    ksnprintf(line, sizeof(line), "RAM : %llu / %llu MiB (%llu%% used | %llu MiB free)",
              (unsigned long long)used_mib, (unsigned long long)total_mib,
              (unsigned long long)pct_ram, (unsigned long long)free_mib);
    fb_draw_text_scaled((uint32_t)cx, (uint32_t)cy, COL_TEXT, 0, 1, 1, line);
    cy += 16;
    draw_progress_bar(cx, cy, cw, 13, used_mib, total_mib, COL_GREEN);
    cy += 20;

    HeapStats hs;
    heap_get_stats(&hs);
    uint64_t pct_heap = hs.total_bytes ? (hs.used_bytes * 100ULL) / hs.total_bytes : 0;
    ksnprintf(line, sizeof(line), "Heap: %llu / %llu KiB (%llu%% used | %llu allocs)",
              (unsigned long long)(hs.used_bytes / 1024ULL),
              (unsigned long long)(hs.total_bytes / 1024ULL),
              (unsigned long long)pct_heap,
              (unsigned long long)hs.alloc_calls);
    fb_draw_text_scaled((uint32_t)cx, (uint32_t)cy, COL_TEXT, 0, 1, 1, line);
    cy += 16;
    draw_progress_bar(cx, cy, cw, 13, hs.used_bytes, hs.total_bytes, th_accent());
    cy += 18;

    /* Live RAM & Heap History Sparklines */
    uint64_t now_t = timer_ticks();
    if (g_mon_hist_cnt == 0 || now_t - g_mon_last_tick >= 50u) {
        g_mon_last_tick = now_t;
        if (g_mon_hist_cnt < MON_HIST_N) {
            g_ram_hist[g_mon_hist_cnt] = (uint8_t)pct_ram;
            g_heap_hist[g_mon_hist_cnt] = (uint8_t)pct_heap;
            g_mon_hist_cnt++;
        } else {
            for (int k = 1; k < MON_HIST_N; ++k) {
                g_ram_hist[k - 1] = g_ram_hist[k];
                g_heap_hist[k - 1] = g_heap_hist[k];
            }
            g_ram_hist[MON_HIST_N - 1] = (uint8_t)pct_ram;
            g_heap_hist[MON_HIST_N - 1] = (uint8_t)pct_heap;
        }
    }
    {
        int32_t gh = 28;
        fb_fill_round_rect(cx, cy, cw, gh, 4, 0x09101E);
        fb_draw_round_rect(cx, cy, cw, gh, 4, th_win_border());
        fb_draw_text_scaled((uint32_t)(cx + 6), (uint32_t)(cy + 3), COL_MUTED, 0, 1, 1, "Live RAM/Heap");
        if (g_mon_hist_cnt >= 2) {
            int32_t gx0 = cx + 118, gw = cw - 124;
            int32_t step = gw / (MON_HIST_N - 1);
            if (step < 2) step = 2;
            for (int k = 1; k < g_mon_hist_cnt; ++k) {
                int32_t x1 = gx0 + (k - 1) * step;
                int32_t x2 = gx0 + k * step;
                if (x2 >= cx + cw - 3) break;
                int32_t y1r = cy + gh - 3 - ((int32_t)g_ram_hist[k - 1] * (gh - 6)) / 100;
                int32_t y2r = cy + gh - 3 - ((int32_t)g_ram_hist[k] * (gh - 6)) / 100;
                fb_draw_line(x1, y1r, x2, y2r, COL_GREEN);
                int32_t y1h = cy + gh - 3 - ((int32_t)g_heap_hist[k - 1] * (gh - 6)) / 100;
                int32_t y2h = cy + gh - 3 - ((int32_t)g_heap_hist[k] * (gh - 6)) / 100;
                fb_draw_line(x1, y1h, x2, y2h, th_accent());
            }
        }
    }
    cy += 34;

    fb_draw_text_scaled((uint32_t)cx, (uint32_t)cy, COL_WARN, 0, 1, 1, "PID  RING  STATE   MEM(KiB) CPU%  INST  TASK");
    cy += 16;
    fb_fill_rect((uint32_t)cx, (uint32_t)cy, (uint32_t)cw, 1, th_win_border());
    cy += 5;

    Task tasks[32];
    int n = sched_snapshot(tasks, 32);
    (void)mx; (void)my;
    int max_show = (w->h - (cy - w->y) - 12) / 18;
    if (max_show < 1) max_show = 1;
    for (int i = 0; i < n && i < max_show; i++) {
        if (tasks[i].pid == g_sel_pid) {
            fb_fill_round_rect(cx, cy - 1, cw, 17, 3, 0x1D3354);
        }
        uint64_t mem_kib = (tasks[i].mem_bytes ? tasks[i].mem_bytes : 16384ULL) / 1024ULL;
        int instances = 0;
        for (int j = 0; j < n; j++)
            if (kstrcmp(tasks[j].name, tasks[i].name) == 0)
                ++instances;
        ksnprintf(line, sizeof(line), "%-4u %-5s %-7s %-8llu %-4llu %-5d %s",
                  tasks[i].pid,
                  tasks[i].is_user ? "R3" : "R0",
                  state_short(tasks[i].state),
                  (unsigned long long)mem_kib,
                  (unsigned long long)tasks[i].cpu_percent,
                  instances,
                  tasks[i].name);
        uint32_t col = (tasks[i].state == TASK_TERMINATING || tasks[i].state == TASK_TERMINATED) ? COL_MUTED
                     : (tasks[i].is_user ? COL_GREEN : COL_TEXT);
        fb_draw_text_scaled((uint32_t)cx, (uint32_t)cy, col, 0, 1, 1, line);
        cy += 18;
    }

}

static void files_join_path(const char *dir, const char *name, char *out, size_t cap) {
    if (!dir || kstrcmp(dir, "/") == 0) ksnprintf(out, cap, "/%s", name);
    else ksnprintf(out, cap, "%s/%s", dir, name);
}

static int files_path_fits(const char *dir, const char *name) {
    return kstrlen(dir) + kstrlen(name) + (kstrcmp(dir, "/") == 0 ? 0u : 1u) < PATH_CAP;
}

static void files_go(const char *dir) {
    if (dir != g_files_cwd) kstrncpy(g_files_cwd, dir, sizeof(g_files_cwd));
    g_files_scroll = 0; g_files_sel = -1; g_files_edit_mode = 0;
}

static void files_refresh(void) {
    uint32_t now = vfs_change_count();
    if (now == g_fchange && kstrcmp(g_fdir, g_files_cwd) == 0) return;
    char keep[VFS_MAX_NAME] = "";
    int same = kstrcmp(g_fdir, g_files_cwd) == 0;
    if (same && g_files_sel >= 0 && g_files_sel < g_fcount) kstrncpy(keep, g_fitems[g_files_sel].name, sizeof(keep));
    g_fchange = now;
    g_fcount = vfs_list_copy(g_files_cwd, g_fitems, VFS_LIST_MAX);
    if (g_fcount < 0) { /* the folder is gone, e.g. the stick was pulled out */
        ksnprintf(g_files_status, sizeof(g_files_status), "%s ist nicht mehr da", g_files_cwd);
        files_go("/");
        g_fcount = vfs_list_copy(g_files_cwd, g_fitems, VFS_LIST_MAX);
        if (g_fcount < 0) g_fcount = 0;
    }
    kstrncpy(g_fdir, g_files_cwd, sizeof(g_fdir));
    if (same) {
        g_files_sel = -1;
        for (int i = 0; i < g_fcount && keep[0]; ++i)
            if (kstrcmp(g_fitems[i].name, keep) == 0) { g_files_sel = i; break; }
        if (g_files_edit_mode == 2 && g_files_sel < 0) g_files_edit_mode = 0;
    }
}

static VfsItem *files_selected(void) {
    files_refresh();
    return (g_files_sel >= 0 && g_files_sel < g_fcount) ? &g_fitems[g_files_sel] : 0;
}

/* The file itself, not its text, goes to the clipboard: as its path */
static void files_copy(void) {
    VfsItem *it = files_selected();
    if (!it || it->type != VFS_FILE) {
        ksnprintf(g_files_status, sizeof(g_files_status), "Bitte zuerst eine Datei auswählen");
        return;
    }
    char full[PATH_CAP];
    if (!files_path_fits(g_files_cwd, it->name)) {
        ksnprintf(g_files_status, sizeof(g_files_status), "Pfad ist zu lang");
        return;
    }
    files_join_path(g_files_cwd, it->name, full, sizeof(full));
    if (clip_set(full, kstrlen(full)) < 0)
        ksnprintf(g_files_status, sizeof(g_files_status), "Zwischenablage konnte nicht gespeichert werden");
    else
        ksnprintf(g_files_status, sizeof(g_files_status), "Kopiert: %s", full);
}

static void files_copy_to(const char *src, const char *dir) {
    char dst[PATH_CAP];
    FileOpsResult rc = fileops_copy_file(src, dir, dst, sizeof(dst));
    if (rc == FILEOPS_OK)
        ksnprintf(g_files_status, sizeof(g_files_status), "Eingefügt: %s", dst);
    else if (rc == FILEOPS_PATH_TOO_LONG)
        ksnprintf(g_files_status, sizeof(g_files_status), "Pfad oder Dateiname ist zu lang");
    else if (rc == FILEOPS_NO_NAME)
        ksnprintf(g_files_status, sizeof(g_files_status), "Kein freier Name für die Kopie");
    else if (rc == FILEOPS_READ_ERROR)
        ksnprintf(g_files_status, sizeof(g_files_status), "Datei konnte nicht gelesen werden");
    else if (rc == FILEOPS_WRITE_ERROR)
        ksnprintf(g_files_status, sizeof(g_files_status), "Schreiben fehlgeschlagen; Ziel bitte prüfen");
    else
        ksnprintf(g_files_status, sizeof(g_files_status), "Nur Dateien können kopiert werden");
}

static void files_paste(void) {
    char src[PATH_CAP];
    int n = clip_get(src, sizeof(src));
    if (n <= 0 || src[0] != '/' || clip_len() >= sizeof(src)) {
        ksnprintf(g_files_status, sizeof(g_files_status), "In der Zwischenablage ist keine Datei");
        return;
    }
    files_copy_to(src, g_files_cwd);
}

static void files_delete(void) {
    VfsItem *it = files_selected();
    if (!it) return;
    if (!files_path_fits(g_files_cwd, it->name)) {
        ksnprintf(g_files_status, sizeof(g_files_status), "Pfad ist zu lang");
        return;
    }
    files_join_path(g_files_cwd, it->name, g_files_delete_path, sizeof(g_files_delete_path));
    g_files_edit_mode = 3;
    ksnprintf(g_files_status, sizeof(g_files_status), "Endgültig löschen? Ordner samt Inhalt!");
}

static void files_confirm_delete(void) {
    FileOpsResult rc = fileops_delete_tree(g_files_delete_path);
    g_files_edit_mode = 0;
    if (rc == FILEOPS_OK) {
        ksnprintf(g_files_status, sizeof(g_files_status), "Gelöscht: %s", g_files_delete_path);
        g_files_sel = -1;
    } else if (rc == FILEOPS_PROTECTED) {
        ksnprintf(g_files_status, sizeof(g_files_status), "Laufwerkswurzel kann nicht gelöscht werden");
    } else {
        ksnprintf(g_files_status, sizeof(g_files_status), "Löschen fehlgeschlagen; Inhalt ggf. teilweise gelöscht");
    }
    g_files_delete_path[0] = '\0';
}

static void files_eject(int i) {
    int rc = usbvol_eject(i);
    if (rc == 0) ksnprintf(g_files_status, sizeof(g_files_status), "%s: Der USB-Stick kann jetzt abgezogen werden", usbvol_path(i));
    else         ksnprintf(g_files_status, sizeof(g_files_status), "%s: Schreibfehler beim Auswerfen - bitte Daten prüfen", usbvol_path(i));
    show_toast(g_files_status);
    files_go("/");
}

static int same_nocase(const char *a, const char *b) {
    for (;; ++a, ++b) {
        char x = *a, y = *b;
        if (x >= 'A' && x <= 'Z') x += 32;
        if (y >= 'A' && y <= 'Z') y += 32;
        if (x != y) return 0;
        if (!x) return 1;
    }
}

static void files_commit_edit(void) {
    size_t l = kstrlen(g_files_input);
    while (l > 0 && g_files_input[l - 1] == ' ') g_files_input[--l] = '\0';
    if (g_files_edit_mode == 0 || g_files_input[0] == '\0') {
        g_files_edit_mode = 0;
        return;
    }
    if (kstrcmp(g_files_input, ".") == 0 || kstrcmp(g_files_input, "..") == 0 ||
        !files_path_fits(g_files_cwd, g_files_input)) {
        ksnprintf(g_files_status, sizeof(g_files_status), "Ungültiger Name oder Pfad zu lang");
        g_files_edit_mode = 0;
        return;
    }
    char dst[PATH_CAP];
    files_join_path(g_files_cwd, g_files_input, dst, sizeof(dst));
    if (g_files_edit_mode == 1) {
        if (vfs_stat(dst, 0, 0) != 0 && vfs_mkdir(dst)) ksnprintf(g_files_status, sizeof(g_files_status), "Ordner erstellt: %s", dst);
        else ksnprintf(g_files_status, sizeof(g_files_status), "Fehler: Name gibt es schon oder ist ungültig");
    } else {
        VfsItem *it = files_selected();
        if (it && it->type == VFS_FILE) {
            char src[PATH_CAP];
            files_join_path(g_files_cwd, it->name, src, sizeof(src));
            const void *data = 0;
            size_t sz = 0;
            if (same_nocase(src, dst)) { /* on FAT32 both names mean the same file */
                ksnprintf(g_files_status, sizeof(g_files_status), "Name unverändert");
            } else if (vfs_stat(dst, 0, 0) == 0) {
                ksnprintf(g_files_status, sizeof(g_files_status), "'%s' gibt es schon", g_files_input);
            } else if (vfs_read_file(src, &data, &sz) == 0 && vfs_write_file(dst, data, sz) == 0) {
                (void)vfs_delete(src);
                ksnprintf(g_files_status, sizeof(g_files_status), "Umbenannt: %s", g_files_input);
            } else {
                ksnprintf(g_files_status, sizeof(g_files_status), "Umbenennen fehlgeschlagen");
            }
        }
    }
    g_files_edit_mode = 0;
    g_files_sel = -1;
}

static void open_path(const char *full, int as_text) {
    VfsType ntype;
    size_t nsize = 0;
    if (vfs_stat(full, &ntype, &nsize) != 0) { char m[PATH_CAP + 24]; ksnprintf(m, sizeof(m), "%s gibt es nicht (mehr)", full); show_toast(m); return; }
    const char *name = full;
    for (const char *q = full; *q; ++q) if (*q == '/' && q[1]) name = q + 1;
    if (ntype == VFS_DIR) {
        files_go(full);
        focus_window(WIN_FILES);
        return;
    }
    if (as_text) { notes_load_file(full); focus_window(WIN_NOTES); return; }
    size_t nl = kstrlen(name);
    const void *fd = 0;
    size_t fs = 0;
    const uint8_t *b = 0;
    if (kstrncmp(full, "/disk", 5) != 0 && kstrncmp(full, "/usb", 4) != 0 && kstrncmp(full, "/intern", 7) != 0 && vfs_read_file(full, &fd, &fs) == 0)
        b = (const uint8_t *)fd;
    int is_elf = (nl >= 4 && kstrcmp(name + nl - 4, ".elf") == 0)
              || (nsize >= 4 && b && b[0] == 0x7F && b[1] == 'E' && b[2] == 'L' && b[3] == 'F');
    if (is_elf) {
        launch_elf_and_report(full, name);
    } else if (nl >= 4 && kstrcmp(name + nl - 4, ".wav") == 0) {
        const char *argv[2] = { "/bin/player.elf", full };
        (void)elf_exec_args("/bin/player.elf", "player", 2, argv);
    } else if (nl >= 3 && kstrcmp(name + nl - 3, ".py") == 0) {
        const char *argv[2] = { "/bin/py.elf", full };
        int pid = elf_exec_args("/bin/py.elf", "py", 2, argv);
        focus_window(WIN_TERM);
        if (pid > 0) term_set_fg_pid((uint32_t)pid);
    } else if (nl >= 3 && kstrcmp(name + nl - 3, ".sh") == 0) {
        char sh_cmd[PATH_CAP + 8];
        ksnprintf(sh_cmd, sizeof(sh_cmd), "sh %s", full);
        focus_window(WIN_TERM);
        shell_exec(&g_shell, sh_cmd);
    } else if (nl >= 2 && kstrcmp(name + nl - 2, ".c") == 0) {
        apps_ide_load(full);
        focus_window(WIN_IDE);
    } else if (nl >= 5 && kstrcmp(name + nl - 5, ".html") == 0) {
        char f_url[PATH_CAP + 8];
        ksnprintf(f_url, sizeof(f_url), "file://%s", full);
        launch_browser(f_url);
    } else if (nl >= 3 && kstrcmp(name + nl - 3, ".md") == 0) {
        const char *argv[2] = { "/bin/writer.elf", full };
        (void)elf_exec_args("/bin/writer.elf", "writer", 2, argv);
    } else if ((nl >= 4 && kstrcmp(name + nl - 4, ".bmp") == 0) ||
               (nl >= 4 && kstrcmp(name + nl - 4, ".png") == 0) ||
               (nl >= 4 && kstrcmp(name + nl - 4, ".ppm") == 0)) {
        const char *argv[2] = { "/bin/viewer.elf", full };
        (void)elf_exec_args("/bin/viewer.elf", "viewer", 2, argv);
    } else {
        notes_load_file(full);
        focus_window(WIN_NOTES);
    }
}

static void files_open_selected(void) {
    VfsItem *it = files_selected();
    if (!it) return;
    char full[PATH_CAP];
    files_join_path(g_files_cwd, it->name, full, sizeof(full));
    open_path(full, 0);
}

static int place_there(int place);
static const char *const g_files_roots[9] = { "/", "/home", "/disk", "/ramdisk", "/bin", "/usb", "/usb2", "/usb3", "/intern" };

static void draw_files_contents(const GuiWindow *w, int32_t mx, int32_t my) {
    int32_t cx = w->x + 12;
    int32_t cy = w->y + TITLEBAR_H + 8;
    int32_t cw = w->w - 24;

    fb_fill_round_rect(cx, cy, cw - 58, 22, 4, 0x09101E);
    fb_draw_round_rect(cx, cy, cw - 58, 22, 4, th_win_border());
    fb_draw_text_scaled((uint32_t)(cx + 8), (uint32_t)(cy + 7), th_accent(), 0, 1, 1, g_files_cwd);
    draw_button(cx + cw - 52, cy, 52, 22, "Hoch", point_in_rect(mx, my, cx + cw - 52, cy, 52, 22) ? COL_BTN_HOVER : COL_BTN_BG, th_accent(), COL_TEXT);
    cy += 30;

    if (g_files_edit_mode == 3) {
        char question[PATH_CAP + 16];
        ksnprintf(question, sizeof(question), "Löschen: %s?", g_files_delete_path);
        fb_set_clip(cx, cy, cw - 112, 22);
        fb_draw_text_scaled((uint32_t)cx, (uint32_t)(cy + 7), COL_WARN, 0, 1, 1, question);
        fb_set_clip(w->x + 2, w->y + TITLEBAR_H + 1, w->w - 4, w->h - TITLEBAR_H - 3);
        draw_button(cx + cw - 106, cy, 48, 22, "Ja", point_in_rect(mx, my, cx + cw - 106, cy, 48, 22) ? COL_RED : 0x7F1D1D, COL_RED, COL_TEXT);
        draw_button(cx + cw - 54, cy, 54, 22, "Nein", point_in_rect(mx, my, cx + cw - 54, cy, 54, 22) ? COL_BTN_HOVER : COL_BTN_BG, th_accent(), COL_TEXT);
        cy += 28;
    } else if (g_files_edit_mode != 0) { /* asks for a name */
        const char *mlbl = (g_files_edit_mode == 1) ? "Ordner:" : "Name:";
        fb_draw_text_scaled((uint32_t)cx, (uint32_t)(cy + 7), COL_WARN, 0, 1, 1, mlbl);
        fb_fill_round_rect(cx + 66, cy, cw - 178, 22, 4, 0x09101E);
        fb_draw_round_rect(cx + 66, cy, cw - 178, 22, 4, th_accent());
        char ibuf[100];
        int fit = (cw - 178 - 12) / 8 - 1, il = (int)kstrlen(g_files_input);
        ksnprintf(ibuf, sizeof(ibuf), "%s_", g_files_input + (il > fit && fit > 0 ? il - fit : 0));
        fb_draw_text_scaled((uint32_t)(cx + 72), (uint32_t)(cy + 7), COL_TEXT, 0, 1, 1, ibuf);
        draw_button(cx + cw - 106, cy, 48, 22, "OK",  point_in_rect(mx, my, cx + cw - 106, cy, 48, 22) ? COL_BTN_HOVER : COL_BTN_BG, COL_GREEN, COL_TEXT);
        draw_button(cx + cw - 54,  cy, 54, 22, "Abbr",point_in_rect(mx, my, cx + cw - 54,  cy, 54, 22) ? COL_RED : 0x7F1D1D, 0xFCA5A5, COL_TEXT);
        cy += 28;
    }

    files_refresh();
    const VfsItem *items = g_fitems;
    int count = g_fcount;

    int max_rows = (w->h - (cy - w->y) - 34) / 24;
    if (max_rows < 1) max_rows = 1;
    if (g_files_scroll >= count) g_files_scroll = (count > 0) ? (count - 1) : 0;
    if (g_files_scroll < 0) g_files_scroll = 0;

    for (int r = 0; r < max_rows && (g_files_scroll + r) < count; r++) {
        int i = g_files_scroll + r;
        int32_t ry = cy + r * 24;
        int hover = point_in_rect(mx, my, cx, ry, cw, 22);
        if (hover || i == g_files_sel) {
            fb_fill_round_rect(cx, ry, cw, 22, 4, (i == g_files_sel) ? 0x1D3A5F : 0x172947);
        }
        char row[VFS_MAX_NAME + 16], size[24];
        int32_t name_w = cw - 120;
        fb_set_clip(cx, ry, name_w, 22);
        if (items[i].type == VFS_DIR) {
            ksnprintf(row, sizeof(row), "[DIR]  %s/", items[i].name);
            fb_draw_text_scaled((uint32_t)(cx + 8), (uint32_t)(ry + 7), COL_WARN, 0, 1, 1, row);
        } else {
            size_t nl = kstrlen(items[i].name);
            const char *tag = "[TXT]";
            uint32_t col = COL_TEXT;
            if (nl >= 4 && kstrcmp(items[i].name + nl - 4, ".elf") == 0) { tag = "[ELF]"; col = COL_GREEN; }
            else if (nl >= 3 && kstrcmp(items[i].name + nl - 3, ".py") == 0) { tag = "[PY ]"; col = 0x38BDF8; }
            else if (nl >= 3 && kstrcmp(items[i].name + nl - 3, ".sh") == 0) { tag = "[SH ]"; col = 0x4ADE80; }
            else if (nl >= 4 && kstrcmp(items[i].name + nl - 4, ".wav") == 0) { tag = "[WAV]"; col = 0xF472B6; }
            else if (nl >= 2 && kstrcmp(items[i].name + nl - 2, ".c") == 0) { tag = "[C  ]"; col = 0x60A5FA; }
            else if (nl >= 5 && kstrcmp(items[i].name + nl - 5, ".html") == 0) { tag = "[HTM]"; col = 0x2DD4BF; }
            else if ((nl >= 4 && kstrcmp(items[i].name + nl - 4, ".bmp") == 0) ||
                     (nl >= 4 && kstrcmp(items[i].name + nl - 4, ".png") == 0) ||
                     (nl >= 4 && kstrcmp(items[i].name + nl - 4, ".ppm") == 0)) { tag = "[IMG]"; col = 0xFBBF24; }
            ksnprintf(row, sizeof(row), "%s  %s", tag, items[i].name);
            fb_draw_text_scaled((uint32_t)(cx + 8), (uint32_t)(ry + 7), col, 0, 1, 1, row);
            fb_set_clip(w->x + 2, w->y + TITLEBAR_H + 1, w->w - 4, w->h - TITLEBAR_H - 3);
            if (items[i].size < 10000000u) ksnprintf(size, sizeof(size), "%llu B", (unsigned long long)items[i].size);
            else ksnprintf(size, sizeof(size), "%llu MB", (unsigned long long)(items[i].size / 1048576u));
            fb_draw_text_scaled((uint32_t)(cx + cw - 8 - (int32_t)kstrlen(size) * 8), (uint32_t)(ry + 7), COL_MUTED, 0, 1, 1, size);
        }
        fb_set_clip(w->x + 2, w->y + TITLEBAR_H + 1, w->w - 4, w->h - TITLEBAR_H - 3);
    }

    fb_draw_text_scaled((uint32_t)cx, (uint32_t)(w->y + w->h - 22), COL_MUTED, 0, 1, 1, g_files_status);
}

static TextPane notes_pane(const GuiWindow *w) {
    TextPane p = { w->x + 12, w->y + TITLEBAR_H + 26, w->w - 24, w->h - TITLEBAR_H - 54, 40 };
    return p;
}

static void draw_notes_contents(const GuiWindow *w, int focused, int32_t mx, int32_t my) {
    int32_t cx = w->x + 12;
    int32_t cy = w->y + TITLEBAR_H + 8;
    (void)mx; (void)my;
    char head[PATH_CAP + 2];
    ksnprintf(head, sizeof(head), "%s%s", g_notes_path, te_dirty(&g_notes) ? "*" : "");
    fb_set_clip(cx, cy, w->w - 24, 24);
    fb_draw_text_scaled((uint32_t)cx, (uint32_t)(cy + 3), th_accent(), 0, 1, 1, head);
    fb_set_clip(w->x + 2, w->y + TITLEBAR_H + 1, w->w - 4, w->h - TITLEBAR_H - 3);

    TextPane p = notes_pane(w);
    tp_draw(&g_notes, &p, focused, 0, focused ? th_accent() : th_win_border());
    fb_draw_text_scaled((uint32_t)cx, (uint32_t)(w->y + w->h - 22), COL_MUTED, 0, 1, 1, g_notes_status);
}

static void draw_hw_contents(const GuiWindow *w, int32_t mx, int32_t my) {
    int32_t cx = w->x + 14;
    int32_t cy = w->y + TITLEBAR_H + 10;
    int32_t cw = w->w - 28;
    char line[96];

    fb_draw_text_scaled((uint32_t)cx, (uint32_t)cy, th_accent(), 0, 1, 1, "MariniOS v1.2 - x86-64 Prism-Glass-Arbeitsstation");
    cy += 16;
    ksnprintf(line, sizeof(line), "Eigenentwicklung in C/Assembler | Kompiliert am %s um %s", __DATE__, __TIME__);
    fb_draw_text_scaled((uint32_t)cx, (uint32_t)cy, COL_MUTED, 0, 1, 1, line);
    cy += 18;
    fb_draw_text_scaled((uint32_t)cx, (uint32_t)cy, COL_TEXT, 0, 1, 1,
                        "Limine-Boot | Higher-Half-Kernel | W^X/NX | SMP | Ring-3 ELF");
    cy += 16;
    fb_draw_text_scaled((uint32_t)cx, (uint32_t)cy, COL_TEXT, 0, 1, 1,
                        "C-Compiler & IDE | Shell | MariniWeb | Gemini AI | Task & Crash Manager");
    cy += 16;
    fb_draw_text_scaled((uint32_t)cx, (uint32_t)cy, COL_TEXT, 0, 1, 1,
                        "FAT32/AHCI/NVMe/USB | TLS 1.2/1.3 | Python-Subset | GPL-3.0-or-later");
    cy += 18;

    ksnprintf(line, sizeof(line), "SMP:%u/%u CPU | Disk:%s | USB3:%d | Net:%s | Snd:%s",
              smp_online_count(), smp_cpu_count(),
              ahci_is_ready() ? "AHCI" : "-",
              xhci_hid_device_count(),
              net_is_ready() ? net_driver_name() : "-",
              audio_has_ac97() ? "AC97" : "Spkr");
    fb_draw_text_scaled((uint32_t)cx, (uint32_t)cy, COL_GREEN, 0, 1, 1, line);
    cy += 18;

    if (ahci_is_ready()) {
        ksnprintf(line, sizeof(line), "SATA: %s (%llu MiB) | %s",
                  ahci_model(), (unsigned long long)((ahci_sector_count() * 512ULL) / (1024ULL * 1024ULL)),
                  fat32v_writable(0) ? "beschreibbar" : "schreibgeschützt");
    } else {
        ksnprintf(line, sizeof(line), "RAMDisk: %llu B (%d files) at /ramdisk",
                  (unsigned long long)tar_ramdisk_bytes(), tar_ramdisk_files());
    }
    fb_draw_text_scaled((uint32_t)cx, (uint32_t)cy, th_accent(), 0, 1, 1, line);
    cy += 22;

    fb_draw_text_scaled((uint32_t)cx, (uint32_t)cy, COL_WARN, 0, 1, 1, "BDF       VID:DID   VENDOR   DEVICE CLASS");
    cy += 16;
    fb_fill_rect((uint32_t)cx, (uint32_t)cy, (uint32_t)cw, 1, th_win_border());
    cy += 6;

    int cnt = pci_device_count();
    int max_rows = (w->h - TITLEBAR_H - 216) / 18;
    for (int i = 0; i < cnt && i < max_rows; i++) {
        const PciDevice *d = pci_get_device(i);
        ksnprintf(line, sizeof(line), "%02x:%02x.%u   %04x:%04x %-8s %s",
                  d->bus, d->slot, d->func, d->vendor_id, d->device_id,
                  pci_vendor_name(d->vendor_id),
                  pci_class_name(d->class_code, d->subclass, d->prog_if));
        fb_draw_text_scaled((uint32_t)cx, (uint32_t)cy, COL_TEXT, 0, 1, 1, line);
        cy += 18;
    }

    (void)mx; (void)my;
    int32_t ty = w->y + w->h - 44;
    ksnprintf(line, sizeof(line), "Design: %s | Tastatur: %s | Bild: %llux%llu", g_themes[g_theme_id].name,
              ps2_get_keymap() == KEYMAP_DE ? "Deutsch" : "Englisch", (unsigned long long)g_scr_w, (unsigned long long)g_scr_h);
    fb_draw_text_scaled((uint32_t)cx, (uint32_t)ty, th_accent(), 0, 1, 1, line);
    fb_draw_text_scaled((uint32_t)cx, (uint32_t)(ty + 18), COL_MUTED, 0, 1, 1, "Ändern über die Menüs oben im Fenster");
}

/* ---- menus of the windows ---- */
static const MbItem m_edit[] = {
    { "Rückgängig", "Strg+Z", C_UNDO }, { "Wiederholen", "Strg+Y", C_REDO }, { "-", 0, 0 },
    { "Ausschneiden", "Strg+X", C_CUT }, { "Kopieren", "Strg+C", C_COPY }, { "Einfügen", "Strg+V", C_PASTE }, { "-", 0, 0 },
    { "Alles markieren", "Strg+A", C_ALL }, { 0, 0, 0 }
};
static const MbItem m_ide_file[] = {
    { "Neu", 0, C_NEW }, { "Öffnen ...", 0, C_OPEN }, { "Speichern", "Strg+S", C_SAVE }, { "Speichern unter ...", 0, C_SAVEAS },
    { "-", 0, 0 }, { "Schließen", 0, C_CLOSE }, { 0, 0, 0 }
};
static const MbItem m_ide_prog[] = {
    { "Übersetzen und starten", 0, C_BUILDRUN }, { "Nur übersetzen", 0, C_BUILD }, { "Starten", 0, C_RUN }, { "-", 0, 0 },
    { "KI zum Programm fragen", 0, C_ASKAI }, { 0, 0, 0 }
};
static const MbItem m_notes_file[] = {
    { "Neu", 0, C_NEW }, { "Öffnen ...", 0, C_OPEN }, { "Speichern", "Strg+S", C_SAVE }, { "-", 0, 0 }, { "Schließen", 0, C_CLOSE }, { 0, 0, 0 }
};
static const MbItem m_files_file[] = {
    { "Öffnen", "Enter", C_FOPEN }, { "Mit Texteditor öffnen", 0, C_FEDIT }, { "Auf den Desktop legen", 0, C_FDESK }, { "-", 0, 0 },
    { "Neuer Ordner ...", 0, C_FMKDIR }, { "Umbenennen ...", 0, C_FREN }, { "Löschen", 0, C_FDEL }, { "-", 0, 0 },
    { "USB-Stick auswerfen", 0, C_FEJECT }, { "Schließen", 0, C_CLOSE }, { 0, 0, 0 }
};
static const MbItem m_files_edit[] = { { "Kopieren", "Strg+C", C_COPY }, { "Einfügen", "Strg+V", C_PASTE }, { 0, 0, 0 } };
static const MbItem m_files_go[] = {
    { "Eine Ebene höher", 0, C_GOUP }, { "-", 0, 0 }, { "Hauptordner /", 0, C_GO + 0 }, { "Eigene Dateien /home", 0, C_GO + 1 },
    { "Laufwerk /disk", 0, C_GO + 2 }, { "Programme /bin", 0, C_GO + 4 }, { "RAM-Disk /ramdisk", 0, C_GO + 3 }, { "-", 0, 0 },
    { "USB-Stick /usb", 0, C_GO + 5 }, { "USB-Stick /usb2", 0, C_GO + 6 }, { "USB-Stick /usb3", 0, C_GO + 7 }, { "Interne Platte /intern", 0, C_GO + 8 }, { 0, 0, 0 }
};
static const MbItem m_term_edit[] = { { "Kopieren", "Strg+C", C_COPY }, { "Einfügen", "Strg+V", C_PASTE }, { "-", 0, 0 }, { "Anzeige leeren", 0, C_TCLEAR }, { 0, 0, 0 } };
static const MbItem m_mon[] = {
    { "Markierten Prozess normal beenden", 0, C_TKILL },
    { "Markierten Prozess sofort beenden", 0, C_TFORCE },
    { "Beendete entfernen", 0, C_TREAP },
    { "Liste aktualisieren", 0, C_TREFRESH }, { "-", 0, 0 },
    { "Test: counter.elf", 0, C_TCOUNTER }, { "Test: hello.elf", 0, C_THELLO }, { 0, 0, 0 }
};
static const MbItem m_theme[] = {
    { "Aurora", 0, C_THEME + 0 }, { "Neon", 0, C_THEME + 1 }, { "Obsidian", 0, C_THEME + 2 }, { 0, 0, 0 }
};
static const MbItem m_res[] = {
    { "800 x 600", 0, C_RES + 0 }, { "1024 x 768", 0, C_RES + 1 }, { "1280 x 720", 0, C_RES + 2 }, { "1280 x 800", 0, C_RES + 3 },
    { "1600 x 900", 0, C_RES + 4 }, { "1920 x 1080", 0, C_RES + 5 }, { 0, 0, 0 }
};
static const MbItem m_keys[] = { { "Deutsch (QWERTZ)", 0, C_KEYDE }, { "Englisch (QWERTY)", 0, C_KEYUS }, { 0, 0, 0 } };
static const MbItem m_hwtest[] = { { "Netzwerk: Ping 10.0.2.2", 0, C_PING }, { "SATA abgleichen", 0, C_SYNC }, { "Ton abspielen", 0, C_CHIME }, { 0, 0, 0 } };
static const MbItem m_gem[] = {
    { "Frage senden", "Enter", C_GSEND }, { "C-Programm erzeugen", 0, C_GGEN }, { "-", 0, 0 },
    { "Antwort in die C-IDE", 0, C_GIDE }, { "Als .c speichern", 0, C_GSAVE }, { 0, 0, 0 }
};
static const MbItem m_gem_edit[] = { { "Antwort kopieren", "Strg+C", C_COPY }, { "Einfügen", "Strg+V", C_PASTE }, { 0, 0, 0 } };
static const MbItem m_crash[] = {
    { "Bericht speichern", 0, C_XSAVE }, { "Gemini fragen", 0, C_XASK }, { "Liste leeren", 0, C_XCLEAR }, { 0, 0, 0 }
};
static const MbItem m_crash_test[] = { { "Seitenfehler (#PF)", 0, C_XPF }, { "Division durch 0 (#DE)", 0, C_XDE }, { 0, 0, 0 } };

static const MbMenu g_menus_ide[]   = { { "Datei", m_ide_file }, { "Bearbeiten", m_edit }, { "Programm", m_ide_prog }, { 0, 0 } };
static const MbMenu g_menus_notes[] = { { "Datei", m_notes_file }, { "Bearbeiten", m_edit }, { 0, 0 } };
static const MbMenu g_menus_files[] = { { "Datei", m_files_file }, { "Bearbeiten", m_files_edit }, { "Gehe zu", m_files_go }, { 0, 0 } };
static const MbMenu g_menus_term[]  = { { "Bearbeiten", m_term_edit }, { 0, 0 } };
static const MbMenu g_menus_mon[]   = { { "Prozess", m_mon }, { 0, 0 } };
static const MbMenu g_menus_hw[]    = { { "Design", m_theme }, { "Auflösung", m_res }, { "Tastatur", m_keys }, { "Test", m_hwtest }, { 0, 0 } };
static const MbMenu g_menus_gem[]   = { { "KI", m_gem }, { "Bearbeiten", m_gem_edit }, { 0, 0 } };
static const MbMenu g_menus_crash[] = { { "Protokoll", m_crash }, { "Test", m_crash_test }, { 0, 0 } };

static const MbItem m_sys[] = {
    { "Einstellungen", 0, C_SETTINGS }, { "Über MariniOS", 0, C_ABOUT }, { "-", 0, 0 },
    { "Design Aurora", 0, C_THEME + 0 }, { "Design Neon", 0, C_THEME + 1 }, { "Design Obsidian", 0, C_THEME + 2 }, { "-", 0, 0 },
    { "Tastatur Deutsch", 0, C_KEYDE }, { "Tastatur Englisch", 0, C_KEYUS }, { "-", 0, 0 },
    { "Neu starten", 0, C_REBOOT }, { "Ausschalten", 0, C_POWEROFF }, { 0, 0, 0 }
};
static const MbItem m_desk[] = {
    { "Neues Symbol ...", 0, C_DNEW }, { "Symbole aufräumen", 0, C_DGRID }, { "Am Raster ausrichten", 0, C_DSNAP }, { "-", 0, 0 },
    { "Standardsymbole", 0, C_DDEFAULT }, { 0, 0, 0 }
};
static const MbItem m_save[] = {
    { "Jetzt sichern", 0, C_SNOW }, { "Automatisch sichern", 0, C_SAUTO }, { "-", 0, 0 },
    { "Ort: Platte oder Image (/disk)", 0, C_SPLACE + 0 }, { "Ort: USB-Stick /usb", 0, C_SPLACE + 1 },
    { "Ort: USB-Stick /usb2", 0, C_SPLACE + 2 }, { "Ort: USB-Stick /usb3", 0, C_SPLACE + 3 }, { "Ort: Interne Platte /intern", 0, C_SPLACE + 4 }, { "-", 0, 0 },
    { "Interne Platte beschreibbar", 0, C_SUNLOCK }, { "-", 0, 0 },
    { "Gesicherten Zustand laden", 0, C_SLOAD }, { 0, 0, 0 }
};
static const MbMenu g_menus_top[] = { { "System", m_sys }, { "Desktop", m_desk }, { "Sichern", m_save }, { 0, 0 } };

static MenuBar g_mbar[WIN_COUNT];
static MenuBar g_topmenu;
static int     g_state_win = -1; /* window whose menu is asking for the state of an item */

static int menu_state(int cmd);
static const uint32_t g_res[6][2] = { { 800, 600 }, { 1024, 768 }, { 1280, 720 }, { 1280, 800 }, { 1600, 900 }, { 1920, 1080 } };

static const MbMenu *window_menu(int id) {
    if (id == WIN_IDE) return g_menus_ide;
    if (id == WIN_NOTES) return g_menus_notes;
    if (id == WIN_FILES) return g_menus_files;
    if (id == WIN_TERM) return g_menus_term;
    if (id == WIN_SYSMON) return g_menus_mon;
    if (id == WIN_HW) return g_menus_hw;
    if (id == WIN_GEMINI) return g_menus_gem;
    if (id == WIN_CRASH) return g_menus_crash;
    return 0;
}

static void place_menu(int id) {
    MenuBar *b = &g_mbar[id];
    b->menus = window_menu(id);
    b->state = menu_state;
    b->x = g_wins[id].x + 2;
    b->y = g_wins[id].y + TITLEBAR_H + 1;
    b->w = g_wins[id].w - 4;
    b->max_x = (int32_t)g_scr_w;
    b->max_y = (int32_t)g_scr_h;
}

static void place_top_menu(void) {
    g_topmenu.menus = g_menus_top;
    g_topmenu.state = menu_state;
    g_topmenu.x = 126; g_topmenu.y = 2; g_topmenu.w = 230;
    g_topmenu.max_x = (int32_t)g_scr_w;
    g_topmenu.max_y = (int32_t)g_scr_h;
}

/* The part of a window below its menu; drawing and clicks use it like a whole window */
static GuiWindow content_win(int id) {
    GuiWindow w = g_wins[id];
    if (window_menu(id)) { w.y += MB_H; w.h -= MB_H; }
    return w;
}

static void draw_window(int id, int focused, int32_t mx, int32_t my) {
    if (!win_is_open(id)) return;
    int32_t wx, wy, ww, wh;
    const char *wtitle = "";
    win_get_rect(id, &wx, &wy, &ww, &wh, &wtitle);

    /* Soft glass shadow */
    fb_fill_round_rect_alpha(wx + 6, wy + 7, ww, wh, 9, 0x02050E, 120);

    /* Frosted dark window frame */
    fb_fill_round_rect_alpha(wx, wy, ww, wh, 8, th_win_bg(), 242);
    fb_draw_round_rect(wx, wy, ww, wh, 8, focused ? th_accent() : th_win_border());

    /* Titlebar */
    fb_fill_round_rect(wx + 1, wy + 1, ww - 2, TITLEBAR_H - 1, 7,
                       focused ? th_title_act() : th_title_in());
    fb_fill_rect((uint32_t)(wx + 1), (uint32_t)(wy + TITLEBAR_H - 7), (uint32_t)(ww - 2), 7,
                 focused ? th_title_act() : th_title_in());
    fb_fill_rect((uint32_t)(wx + 1), (uint32_t)(wy + TITLEBAR_H), (uint32_t)(ww - 2), 1,
                 focused ? th_accent() : th_win_border());

    fb_set_clip(wx + 8, wy + 2, ww - 84, TITLEBAR_H - 2);
    fb_draw_text_scaled((uint32_t)(wx + 12), (uint32_t)(wy + 11), COL_TEXT, 0, 1, 1, wtitle);
    fb_clear_clip();

    /* Window control buttons: Minimize (_), Maximize (+), Close (x) */
    {
        int32_t mnx = wx + ww - 72, mxx = wx + ww - 50, clx = wx + ww - 28, cby = wy + 6;
        draw_button(mnx, cby, 18, 18, "_", point_in_rect(mx, my, mnx, cby, 18, 18) ? 0xD97706 : 0x334155, 0xFBBF24, 0xFFFFFF);
        draw_button(mxx, cby, 18, 18, "+", point_in_rect(mx, my, mxx, cby, 18, 18) ? 0x059669 : 0x334155, 0x34D399, 0xFFFFFF);
        draw_button(clx, cby, 20, 18, "x", point_in_rect(mx, my, clx, cby, 20, 18) ? COL_RED : 0x7F1D1D, 0xFCA5A5, 0xFFFFFF);
    }

    if (id >= WIN_COUNT) {
        UserWinSlot *uw = uwin_get_slot(id - WIN_COUNT);
        if (uw && uw->active && uw->fb_kernel) {
            int32_t vx = wx + 2, vy = wy + TITLEBAR_H;
            if (uw->vw == uw->w && uw->vh == uw->h) {
                fb_blit_xrgb(vx, vy, uw->w, uw->h, uw->fb_kernel);
            } else if (uw->resizable) { /* the program has not drawn in the new size yet */
                int32_t cw = uw->w < uw->vw ? uw->w : uw->vw, ch = uw->h < uw->vh ? uw->h : uw->vh;
                fb_fill_rect((uint32_t)vx, (uint32_t)vy, (uint32_t)uw->vw, (uint32_t)uw->vh, 0x0B1220);
                fb_blit_part(vx, vy, cw, ch, uw->fb_kernel, uw->w);
            } else {
                int32_t ox, oy, pw, ph;
                uwin_picture_rect(uw, &ox, &oy, &pw, &ph);
                fb_fill_rect((uint32_t)vx, (uint32_t)vy, (uint32_t)uw->vw, (uint32_t)uw->vh, 0x05080F);
                fb_blit_scaled(vx + ox, vy + oy, pw, ph, uw->fb_kernel, uw->w, uw->h);
            }
            uw->dirty = 0;
        }
        return;
    }

    /* Bottom-right resize grip */
    if (!g_wins[id].maximized) {
        fb_draw_line(wx + ww - 12, wy + wh - 3, wx + ww - 3, wy + wh - 12, th_win_border());
        fb_draw_line(wx + ww - 7,  wy + wh - 3, wx + ww - 3, wy + wh - 7,  th_accent());
    }

    const GuiWindow inner = content_win(id);
    const GuiWindow *w = &inner;
    if (window_menu(id)) {
        place_menu(id);
        fb_set_clip(wx + 2, wy + TITLEBAR_H + 1, ww - 4, MB_H);
        mb_draw(&g_mbar[id], 0, 0x131F36, COL_TEXT, COL_BTN_HOVER);
    }
    fb_set_clip(w->x + 2, w->y + TITLEBAR_H + 1, w->w - 4, w->h - TITLEBAR_H - 3);
    if (id == WIN_TERM) draw_terminal_contents(w, focused);
    else if (id == WIN_SYSMON) draw_sysmon_contents(w, mx, my);
    else if (id == WIN_FILES) draw_files_contents(w, mx, my);
    else if (id == WIN_NOTES) draw_notes_contents(w, focused, mx, my);
    else if (id == WIN_HW) draw_hw_contents(w, mx, my);
    else if (id == WIN_IDE) apps_draw_ide(w->x, w->y, w->w, w->h, focused, mx, my);
    else if (id == WIN_BROWSER) apps_draw_browser(w->x, w->y, w->w, w->h, focused, mx, my);
    else if (id == WIN_GEMINI) apps_draw_gemini(w->x, w->y, w->w, w->h, focused, mx, my);
    else if (id == WIN_CRASH) apps_draw_crash(w->x, w->y, w->w, w->h, mx, my);
    fb_clear_clip();
}

static void draw_topbar_dock_and_launcher(int32_t mx, int32_t my) {
    /* 1. Translucent Top Status Bar */
    fb_fill_rect_alpha(0, 0, (int32_t)g_scr_w, TOPBAR_H, th_glass_bar(), 220);
    fb_fill_rect(0, TOPBAR_H - 1, (uint32_t)g_scr_w, 1, th_win_border());

    int hov_start = point_in_rect(mx, my, 6, 3, 92, 22);
    draw_button(6, 3, 92, 22, "MariniOS",
                (g_start_menu_open || hov_start) ? COL_BTN_HOVER : th_title_act(),
                th_accent(), 0xFFFFFF);

    /* Compact MariniOS brand emblem in top status bar */
    draw_marinios_logo(104, 4, 20);

    int foc = top_window();
    place_top_menu();
    mb_draw(&g_topmenu, 0, th_glass_bar(), COL_TEXT, COL_BTN_HOVER);

    /* Running/minimized Ring-3 or extra pills in topbar center */
    int32_t px = 372;
    int32_t max_px = (int32_t)g_scr_w - 262;
    for (int i = WIN_COUNT; i < TOTAL_WINS && px + 96 < max_px; ++i) {
        UserWinSlot *uw = uwin_get_slot(i - WIN_COUNT);
        if (!uw || !uw->active) continue;
        const char *t = uw->title;
        char short_t[11];
        kstrncpy(short_t, (t && t[0]) ? t : "App", sizeof(short_t));
        draw_button(px, 3, 92, 22, short_t,
                    (i == foc) ? th_title_act() : (uw->minimized ? 0x0F172A : 0x162238),
                    (i == foc) ? th_accent() : (uw->minimized ? COL_WARN : th_win_border()), COL_TEXT);
        px += 96;
    }

    /* Right tray: Resolution chip, Theme chip, RAM%, Clock */
    uint64_t used_mib = (pmm_used_pages_count() * PAGE_SIZE) / (1024ULL * 1024ULL);
    uint64_t total_mib = (pmm_total_pages() * PAGE_SIZE) / (1024ULL * 1024ULL);
    Task tasks[32];
    int ntasks = sched_snapshot(tasks, 32);

    char clk_s[32], ram_s[32];
    ksnprintf(ram_s, sizeof(ram_s), "T:%d %lluM", ntasks, (unsigned long long)used_mib);
    (void)total_mib;
    uint32_t hh, mm, ss;
    if (net_get_utc_time(0, 0, 0, &hh, &mm, &ss) == 0) {
        ksnprintf(clk_s, sizeof(clk_s), "%02u:%02u:%02u UTC", hh, mm, ss);
    } else {
        uint64_t sec = timer_uptime_ms() / 1000ULL;
        ksnprintf(clk_s, sizeof(clk_s), "Up %llus", (unsigned long long)sec);
    }

    int32_t rx = (int32_t)g_scr_w - 10;
    int32_t cw = (int32_t)kstrlen(clk_s) * 8;
    rx -= cw;
    fb_draw_text_scaled((uint32_t)rx, 10, COL_TEXT, 0, 1, 1, clk_s);

    rx -= 40;
    draw_button(rx, 3, 34, 22, ps2_keymap_name(),
                point_in_rect(mx, my, rx, 3, 34, 22) ? COL_BTN_HOVER : 0x162238,
                (ps2_get_keymap() == KEYMAP_DE) ? COL_WARN : th_win_border(), COL_TEXT);

    rx -= ((int32_t)kstrlen(ram_s) * 8 + 14);
    fb_draw_text_scaled((uint32_t)rx, 10, COL_GREEN, 0, 1, 1, ram_s);

    /* 2. Floating Bottom Glass Dock */
    int32_t dock_n = 17;
    int32_t item_w = 40;
    int32_t dock_w = dock_n * item_w + 18;
    int32_t dock_x = ((int32_t)g_scr_w - dock_w) / 2;
    int32_t dock_y = (int32_t)g_scr_h - DOCK_H - DOCK_MARGIN;

    fb_fill_round_rect_alpha(dock_x + 4, dock_y + 5, dock_w, DOCK_H, 14, 0x02050E, 115);
    fb_fill_round_rect_alpha(dock_x, dock_y, dock_w, DOCK_H, 14, th_glass_bar(), 210);
    fb_draw_round_rect(dock_x, dock_y, dock_w, DOCK_H, 14, th_win_border());

    for (int i = 0; i < dock_n; ++i) {
        int32_t ix = dock_x + 11 + i * item_w;
        int32_t iy = dock_y + 7;
        int hov = point_in_rect(mx, my, ix - 2, iy - 4, 34, 40);
        if (hov) {
            fb_fill_round_rect_alpha(ix - 3, iy - 4, 34, 36, 8, g_dock[i].accent, 75);
            /* Floating tooltip above dock */
            int32_t tw = (int32_t)kstrlen(g_dock[i].label) * 8 + 14;
            int32_t tx = ix + 14 - tw / 2;
            fb_fill_round_rect_alpha(tx, dock_y - 26, tw, 20, 6, th_glass_bar(), 230);
            fb_draw_round_rect(tx, dock_y - 26, tw, 20, 6, g_dock[i].accent);
            fb_draw_text_scaled((uint32_t)(tx + 7), (uint32_t)(dock_y - 20), COL_TEXT, 0, 1, 1, g_dock[i].label);
        }
        draw_app_icon(ix, hov ? (iy - 3) : iy, g_dock[i].icon, g_dock[i].accent);

        int act = g_dock[i].action;
        int is_running = (act < WIN_COUNT && g_wins[act].open);
        if (is_running) {
            fb_fill_round_rect(ix + 9, dock_y + DOCK_H - 7, 10, 3, 1,
                               (act == foc) ? th_accent() : COL_GREEN);
        }
    }

    /* 3. Grid App Launcher Overlay */
    if (g_start_menu_open) {
        int32_t lw = 568, lh = 364;
        int32_t lx = 10, ly = TOPBAR_H + 8;
        fb_fill_round_rect_alpha(lx + 6, ly + 7, lw, lh, 12, 0x02050E, 130);
        fb_fill_round_rect_alpha(lx, ly, lw, lh, 12, th_glass_bar(), 240);
        fb_draw_round_rect(lx, ly, lw, lh, 12, th_accent());

        fb_draw_text_scaled((uint32_t)(lx + 16), (uint32_t)(ly + 14), th_accent(), 0, 1, 1,
                            "Programme (Rechtsklick: Symbol auf den Desktop)");
        fb_fill_rect((uint32_t)(lx + 14), (uint32_t)(ly + 30), (uint32_t)(lw - 28), 1, th_win_border());

        for (int i = 0; i < APP_N; ++i) {
            int col = i % 4, row = i / 4;
            int32_t tx = lx + 14 + col * 136;
            int32_t ty = ly + 40 + row * 52;
            int hov = point_in_rect(mx, my, tx, ty, 128, 46);
            fb_fill_round_rect_alpha(tx, ty, 128, 46, 8, hov ? COL_BTN_HOVER : 0x162238, hov ? 220 : 180);
            fb_draw_round_rect(tx, ty, 128, 46, 8, hov ? g_apps[i].accent : th_win_border());
            draw_app_icon(tx + 8, ty + 9, g_apps[i].icon, g_apps[i].accent);
            fb_draw_text_scaled((uint32_t)(tx + 42), (uint32_t)(ty + 19), COL_TEXT, 0, 1, 1, g_apps[i].label);
        }

    }
}

static void files_up(void) {
    char up[PATH_CAP];
    kstrncpy(up, g_files_cwd, sizeof(up));
    size_t len = kstrlen(up);
    while (len > 1 && up[len - 1] != '/') len--;
    if (len > 1) len--;
    up[len] = '\0';
    files_go(up[0] ? up : "/");
}

static int g_fdrag = -1;
static int32_t g_fdrag_x, g_fdrag_y;
static int g_fdrag_open;
static char g_fdrag_path[PATH_CAP];

static int files_row_at(const GuiWindow *w, int32_t mx, int32_t my) {
    int32_t cx = w->x + 12;
    int32_t cy = w->y + TITLEBAR_H + 8;
    int32_t cw = w->w - 24;
    cy += 30 + (g_files_edit_mode ? 28 : 0);
    int max_rows = (w->h - (cy - w->y) - 34) / 24;
    for (int r = 0; r < max_rows && g_files_scroll + r < g_fcount; ++r)
        if (point_in_rect(mx, my, cx, cy + r * 24, cw, 22)) return g_files_scroll + r;
    return -1;
}

static void handle_files_click(const GuiWindow *w, int32_t mx, int32_t my) {
    int32_t cx = w->x + 12;
    int32_t cy = w->y + TITLEBAR_H + 8;
    int32_t cw = w->w - 24;

    if (point_in_rect(mx, my, cx + cw - 52, cy, 52, 22)) { files_up(); return; }
    cy += 30;
    files_refresh();
    if (g_files_edit_mode != 0) {
        if (point_in_rect(mx, my, cx + cw - 106, cy, 48, 22)) {
            if (g_files_edit_mode == 3) files_confirm_delete();
            else files_commit_edit();
        } else if (point_in_rect(mx, my, cx + cw - 54, cy, 54, 22)) {
            g_files_edit_mode = 0;
            g_files_delete_path[0] = '\0';
            ksnprintf(g_files_status, sizeof(g_files_status), "Abgebrochen");
        }
        return;
    }

    int i = files_row_at(w, mx, my);
    if (i >= 0) {
        if (!files_path_fits(g_files_cwd, g_fitems[i].name)) {
            ksnprintf(g_files_status, sizeof(g_files_status), "Pfad ist zu lang");
            return;
        }
        g_fdrag_open = g_files_sel == i;
        g_files_sel = i;
        files_join_path(g_files_cwd, g_fitems[i].name, g_fdrag_path, sizeof(g_fdrag_path));
        g_fdrag = i; g_fdrag_x = mx; g_fdrag_y = my;
        ksnprintf(g_files_status, sizeof(g_files_status), "%s: zweiter Klick öffnet, auf Ordner ziehen kopiert", g_fitems[i].name);
    }
}

static int g_press_win = -1; /* program window that got the last button press */

/* Pointer movement and button release for program windows. A window keeps
 * getting both while the button is held, even if the pointer leaves it. */
static void user_window_pointer(int32_t mx, int32_t my, uint32_t btn, int moved)
{
    int id = g_press_win;
    int32_t wx, wy, ww, wh;
    if (id >= 0 && id < WIN_COUNT) { /* our own windows with text in them */
        const GuiWindow inner = content_win(id);
        const GuiWindow *w = &inner;
        int phase = (btn & 1) ? TP_DRAG : TP_UP;
        if (id == WIN_IDE) apps_drag_ide(w->x, w->y, w->w, w->h, mx, my, phase == TP_UP);
        else if (id == WIN_NOTES) { TextPane p = notes_pane(w); (void)tp_mouse(&g_notes, &p, mx, my, phase); }
        else if (id == WIN_TERM) term_mouse(w, mx, my, phase);
        if (phase == TP_UP) g_press_win = -1;
        return;
    }
    if (id < 0) {
        for (int zi = TOTAL_WINS - 1; zi >= 0 && id < 0; --zi) {
            int w = g_zorder[zi];
            if (!win_is_open(w)) continue;
            win_get_rect(w, &wx, &wy, &ww, &wh, 0);
            if (point_in_rect(mx, my, wx, wy, ww, wh)) id = w;
        }
        if (id < WIN_COUNT || my < wy + TITLEBAR_H) return;
    }
    if (!win_is_open(id)) { g_press_win = -1; return; }
    win_get_rect(id, &wx, &wy, &ww, &wh, 0);
    if (moved) uwin_push_move(id - WIN_COUNT, mx - (wx + 2), my - (wy + TITLEBAR_H), btn & 1u);
    if (g_press_win >= 0 && !(btn & 1)) {
        uwin_push_up(id - WIN_COUNT, mx - (wx + 2), my - (wy + TITLEBAR_H));
        g_press_win = -1;
    }
}

/* ---- dialog: new icon, or a new name for one ---- */
static int      g_dlg_open = 0;          /* 1 = new icon, 2 = rename */
static int      g_dlg_icon = -1;
static TextEd   g_dlg_field;
static char     g_dlg_note[96] = "";
static int32_t  g_dlg_x = -1, g_dlg_y = -1; /* wanted place of the new icon */

#define DLG_W 540
static int32_t dlg_h(void) { return g_dlg_open == 1 ? 384 : 130; }

static TextPane dlg_pane(int32_t x, int32_t y) {
    TextPane p = { x + 16, y + dlg_h() - 76, DLG_W - 32, 24, 0 };
    return p;
}

static void dlg_place(int32_t *x, int32_t *y) {
    *x = ((int32_t)g_scr_w - DLG_W) / 2;
    *y = ((int32_t)g_scr_h - dlg_h()) / 2 - 20;
    if (*y < TOPBAR_H + 4) *y = TOPBAR_H + 4;
}

static void icon_dialog_open(int kind, int icon, int32_t px, int32_t py) {
    g_dlg_open = kind;
    g_dlg_icon = icon;
    g_dlg_x = px; g_dlg_y = py;
    g_dlg_note[0] = '\0';
    const DeskIcon *d = desk_get(icon);
    const char *t = kind == 2 && d ? d->label : "";
    (void)te_set(&g_dlg_field, t, (int)kstrlen(t));
    g_dlg_field.cur = g_dlg_field.n; /* all selected: typing replaces it */
}

static void icon_dialog_done(void) {
    char t[196];
    kstrncpy(t, g_dlg_field.b, sizeof(t));
    size_t l = kstrlen(t);
    while (l > 0 && t[l - 1] == ' ') t[--l] = '\0';
    if (!l) { ksnprintf(g_dlg_note, sizeof(g_dlg_note), "Bitte etwas eingeben"); return; }
    if (g_dlg_open == 2) {
        DeskIcon *d = desk_get(g_dlg_icon);
        if (d) {
            for (char *q = t; *q; ++q) if (*q == '|') *q = ' ';
            kstrncpy(d->label, t, sizeof(d->label));
            desk_save();
        }
        g_dlg_open = 0;
        return;
    }
    if (t[0] != '/' && !is_web(t)) {
        ksnprintf(g_dlg_note, sizeof(g_dlg_note), "Mit / oder https:// beginnen, z. B. /usb/hallo.c");
        return;
    }
    if (t[0] == '/' && vfs_stat(t, 0, 0) != 0) { ksnprintf(g_dlg_note, sizeof(g_dlg_note), "Das gibt es nicht"); return; }
    if (desk_new(t, g_dlg_x, g_dlg_y)) g_dlg_open = 0;
}

static void icon_dialog_key(char c) {
    if (c == 27) { g_dlg_open = 0; return; }
    if (c == '\n') { icon_dialog_done(); return; }
    g_dlg_note[0] = '\0';
    if (c == 22) { /* one line only */
        char one[190];
        int n = clip_get(one, sizeof(one)), m = 0;
        while (m < n && one[m] != '\n' && one[m] != '\r') ++m;
        (void)te_insert(&g_dlg_field, one, m);
        te_show(&g_dlg_field);
        return;
    }
    if (tp_clip_key(&g_dlg_field, c, g_dlg_note, sizeof(g_dlg_note))) return;
    (void)te_key(&g_dlg_field, (uint8_t)c);
}

static void icon_dialog_mouse(int32_t mx, int32_t my, int phase) {
    int32_t x, y;
    dlg_place(&x, &y);
    TextPane p = dlg_pane(x, y);
    if (phase != TP_DOWN) { (void)tp_mouse(&g_dlg_field, &p, mx, my, phase); return; }
    if (tp_mouse(&g_dlg_field, &p, mx, my, TP_DOWN)) return;
    int32_t by = y + dlg_h() - 40;
    if (point_in_rect(mx, my, x + DLG_W - 226, by, 100, 26)) { icon_dialog_done(); return; }
    if (point_in_rect(mx, my, x + DLG_W - 116, by, 100, 26)) { g_dlg_open = 0; return; }
    for (int i = 0; g_dlg_open == 1 && i < APP_N; ++i) {
        if (!point_in_rect(mx, my, x + 16 + (i % 3) * 170, y + 54 + (i / 3) * 28, 166, 25)) continue;
        char t[24];
        ksnprintf(t, sizeof(t), "app:%s", g_apps[i].key);
        if (desk_new(t, g_dlg_x, g_dlg_y)) g_dlg_open = 0;
        return;
    }
}

static void draw_icon_dialog(int32_t mx, int32_t my) {
    if (!g_dlg_open) return;
    int32_t x, y, h = dlg_h();
    dlg_place(&x, &y);
    fb_fill_round_rect_alpha(x + 6, y + 7, DLG_W, h, 10, 0x02050E, 150);
    fb_fill_round_rect(x, y, DLG_W, h, 10, 0x101B30);
    fb_draw_round_rect(x, y, DLG_W, h, 10, th_accent());
    fb_draw_text_scaled((uint32_t)(x + 16), (uint32_t)(y + 14), th_accent(), 0, 1, 1,
                        g_dlg_open == 1 ? "Neues Symbol auf dem Desktop" : "Symbol umbenennen");
    if (g_dlg_open == 1) {
        fb_draw_text_scaled((uint32_t)(x + 16), (uint32_t)(y + 36), COL_MUTED, 0, 1, 1, "Programm anklicken:");
        for (int i = 0; i < APP_N; ++i) {
            int32_t bx = x + 16 + (i % 3) * 170, by = y + 54 + (i / 3) * 28;
            fb_fill_round_rect(bx, by, 166, 25, 4, point_in_rect(mx, my, bx, by, 166, 25) ? COL_BTN_HOVER : 0x1A2943);
            fb_fill_round_rect(bx + 8, by + 8, 9, 9, 2, g_apps[i].accent);
            fb_draw_text_scaled((uint32_t)(bx + 26), (uint32_t)(by + 9), COL_TEXT, 0, 1, 1, g_apps[i].label);
        }
    }
    TextPane p = dlg_pane(x, y);
    fb_draw_text_scaled((uint32_t)(x + 16), (uint32_t)(p.y - 14), COL_MUTED, 0, 1, 1,
                        g_dlg_open == 1 ? "Oder Datei, Ordner oder Webadresse eintippen:" : "Neuer Name:");
    tp_draw(&g_dlg_field, &p, 1, 0, th_accent());
    int32_t by = y + h - 40;
    fb_draw_text_scaled((uint32_t)(x + 16), (uint32_t)(by + 9), COL_WARN, 0, 1, 1, g_dlg_note);
    draw_button(x + DLG_W - 226, by, 100, 26, "OK", point_in_rect(mx, my, x + DLG_W - 226, by, 100, 26) ? COL_BTN_HOVER : COL_BTN_BG, COL_GREEN, COL_TEXT);
    draw_button(x + DLG_W - 116, by, 100, 26, "Abbrechen", point_in_rect(mx, my, x + DLG_W - 116, by, 100, 26) ? COL_BTN_HOVER : COL_BTN_BG, th_win_border(), COL_TEXT);
}

static void menu_command(int win, int cmd);

/* The one open menu, if any; *win = its window or -1 for the bar on top */
static MenuBar *open_menu(int *win) {
    *win = -1;
    if (g_topmenu.open) return &g_topmenu;
    for (int i = 0; i < WIN_COUNT; ++i) {
        if (!g_mbar[i].open) continue;
        if (!win_is_open(i)) { g_mbar[i].open = 0; continue; }
        *win = i;
        return &g_mbar[i];
    }
    return 0;
}

static void handle_mouse_down(int32_t mx, int32_t my) {
    if (g_dlg_open) { icon_dialog_mouse(mx, my, TP_DOWN); return; }
    int mw;
    MenuBar *mb = open_menu(&mw);
    if (mb) {
        int c = mb_down(mb, mx, my);
        if (c > 0) menu_command(mw, c);
        return;
    }
    /* 1. Launcher Overlay if open */
    if (g_start_menu_open) {
        int32_t lw = 568, lh = 364;
        int32_t lx = 10, ly = TOPBAR_H + 8;
        if (point_in_rect(mx, my, lx, ly, lw, lh)) {
            for (int i = 0; i < APP_N; ++i) {
                int col = i % 4, row = i / 4;
                int32_t tx = lx + 14 + col * 136;
                int32_t ty = ly + 40 + row * 52;
                if (point_in_rect(mx, my, tx, ty, 128, 46)) {
                    g_start_menu_open = 0;
                    launch_action(g_apps[i].action, 0);
                    return;
                }
            }
            return;
        }
        g_start_menu_open = 0;
    }

    /* 2. Top Status Bar clicks */
    if (my < TOPBAR_H) {
        if (point_in_rect(mx, my, 6, 3, 92, 22)) {
            g_start_menu_open = !g_start_menu_open;
            return;
        }
        place_top_menu();
        if (mb_down(&g_topmenu, mx, my) != MB_NONE) return;
        int32_t px = 372;
        int32_t max_px = (int32_t)g_scr_w - 262;
        for (int i = WIN_COUNT; i < TOTAL_WINS && px + 96 < max_px; ++i) {
            UserWinSlot *uw = uwin_get_slot(i - WIN_COUNT);
            if (!uw || !uw->active) continue;
            if (point_in_rect(mx, my, px, 3, 92, 22)) {
                if (!uw->minimized && top_window() == i) uw->minimized = 1;
                else focus_window(i);
                return;
            }
            px += 96;
        }
        char clk_s[32];
        uint32_t hh, mm, ss;
        if (net_get_utc_time(0, 0, 0, &hh, &mm, &ss) == 0) ksnprintf(clk_s, sizeof(clk_s), "%02u:%02u:%02u UTC", hh, mm, ss);
        else ksnprintf(clk_s, sizeof(clk_s), "Up %llus", (unsigned long long)(timer_uptime_ms() / 1000ULL));
        int32_t rx = (int32_t)g_scr_w - 10 - (int32_t)kstrlen(clk_s) * 8;
        int32_t kb_x = rx - 40;
        if (point_in_rect(mx, my, kb_x, 3, 34, 22)) {
            ps2_set_keymap(ps2_get_keymap() == KEYMAP_US ? KEYMAP_DE : KEYMAP_US);
            save_os_cfg();
            return;
        }
        return;
    }

    /* 3. Floating Bottom Dock clicks */
    int32_t dock_n = 17, item_w = 40;
    int32_t dock_w = dock_n * item_w + 18;
    int32_t dock_x = ((int32_t)g_scr_w - dock_w) / 2;
    int32_t dock_y = (int32_t)g_scr_h - DOCK_H - DOCK_MARGIN;
    if (point_in_rect(mx, my, dock_x, dock_y, dock_w, DOCK_H)) {
        for (int i = 0; i < dock_n; ++i) {
            int32_t ix = dock_x + 11 + i * item_w;
            if (point_in_rect(mx, my, ix - 3, dock_y, item_w, DOCK_H)) {
                int act = g_dock[i].action;
                launch_action(act, 1);
                return;
            }
        }
        return;
    }

    /* 4. Windows top-to-bottom */
    {
        int edge, rid = resize_target(mx, my, &edge);
        int32_t rx0, ry0, rw0, rh0;
        if (rid >= 0) {
            win_get_rect(rid, &rx0, &ry0, &rw0, &rh0, 0);
            if (!point_in_rect(mx, my, rx0 + rw0 - 72, ry0 + 6, 66, 18)) { focus_window(rid); resize_begin(rid, edge, mx, my); return; }
        }
    }
    for (int zi = TOTAL_WINS - 1; zi >= 0; zi--) {
        int id = g_zorder[zi];
        if (!win_is_open(id)) continue;
        int32_t wx, wy, ww, wh;
        win_get_rect(id, &wx, &wy, &ww, &wh, 0);
        if (point_in_rect(mx, my, wx, wy, ww, wh)) {
            focus_window(id);

            {
                int32_t mnx = wx + ww - 72, mxx = wx + ww - 50, clx = wx + ww - 28, cby = wy + 6;
                UserWinSlot *uw = id >= WIN_COUNT ? uwin_get_slot(id - WIN_COUNT) : 0;
                if (point_in_rect(mx, my, mxx, cby, 18, 18)) { toggle_maximize(id); return; }
                if (point_in_rect(mx, my, mnx, cby, 18, 18)) {
                    if (uw) uw->minimized = 1; else g_wins[id].minimized = 1;
                    return;
                }
                if (point_in_rect(mx, my, clx, cby, 20, 18)) {
                    if (!uw) { g_wins[id].open = 0; return; }
                    if (uw->active) {
                        uint32_t pid = uw->owner_pid;
                        uwin_close(id - WIN_COUNT, pid);
                        sched_request_exit(pid);
                    }
                    return;
                }
            }

            if (point_in_rect(mx, my, wx, wy, ww, TITLEBAR_H)) {
                static uint64_t last_ms = 0;
                static int last_id = -1;
                uint64_t now_ms = timer_uptime_ms();
                if (last_id == id && now_ms - last_ms < 400) { last_id = -1; toggle_maximize(id); return; } /* double click */
                last_id = id;
                last_ms = now_ms;
                g_drag_win = id;
                g_drag_off_x = mx - wx;
                g_drag_off_y = my - wy;
                return;
            }
            if (id >= WIN_COUNT) {
                uwin_push_mouse(id - WIN_COUNT, mx - (wx + 2), my - (wy + TITLEBAR_H), 1);
                g_press_win = id;
                return;
            }

            if (window_menu(id)) {
                place_menu(id);
                int c = mb_down(&g_mbar[id], mx, my);
                if (c > 0) menu_command(id, c);
                if (c != MB_NONE) return;
            }
            const GuiWindow inner = content_win(id);
            const GuiWindow *w = &inner;
            if (id == WIN_SYSMON) {
                int32_t cx = w->x + 14;
                int32_t list_y = w->y + TITLEBAR_H + 10 + 18 + 24 + 16 + 20 + 16 + 22 + 21;
                Task tasks[32];
                int n = sched_snapshot(tasks, 32);
                for (int i = 0; i < n && i < 32; i++) {
                    if (point_in_rect(mx, my, cx, list_y + i * 18, w->w - 28, 17)) {
                        g_sel_pid = tasks[i].pid;
                        return;
                    }
                }
            } else if (id == WIN_FILES) {
                handle_files_click(w, mx, my);
            } else if (id == WIN_NOTES) {
                TextPane p = notes_pane(w);
                if (tp_mouse(&g_notes, &p, mx, my, TP_DOWN)) { g_press_win = id; return; }
            } else if (id == WIN_TERM) {
                term_mouse(w, mx, my, TP_DOWN);
                g_press_win = id;
            } else if (id == WIN_IDE) {
                apps_click_ide(w->x, w->y, w->w, w->h, mx, my);
                g_press_win = id;
            } else if (id == WIN_BROWSER) {
                apps_click_browser(w->x, w->y, w->w, w->h, mx, my);
            } else if (id == WIN_CRASH) {
                apps_click_crash(w->x, w->y, w->w, w->h, mx, my);
            }
            return;
        }
    }

    /* 5. Icons on the desktop: open on release, so that they can be moved */
    int di = desk_hit(mx, my);
    if (di >= 0) {
        g_di_press = di;
        g_di_moving = 0;
        g_di_mx = mx; g_di_my = my;
        g_di_dx = mx - desk_get(di)->x;
        g_di_dy = my - desk_get(di)->y;
    }
}

static void handle_key(char c);

/* A running program gets all lines; at the prompt only the first one is taken and
 * not started, so that pasted text never runs commands by itself. */
static void term_paste(int running) {
    size_t n = 0;
    char *s = clip_dup(&n);
    if (!s) return;
    if (n > 8192) { show_toast("Zu viel Text für das Terminal"); n = 0; }
    int more = 0;
    for (size_t i = 0; i < n; ++i) {
        char c = s[i];
        if (c == '\n') {
            if (!running) { more = i + 1 < n; break; }
            handle_key('\n');
        } else if (c == '\t') {
            handle_key(' ');
        } else if (c >= 32 && c < 127) {
            if (g_term_input_len + 1 >= INPUT_CAP) { more = 1; break; }
            handle_key(c);
        }
    }
    kfree(s);
    if (more) show_toast("Terminal: nur die erste Zeile wurde eingefuegt");
}

/* ---- right-click menu ---- */
typedef struct { const char *label; const char *key; int code; } CtxItem; /* code < 256: a key for the window */
static const CtxItem g_ctx_edit[] = {
    { "Rückgängig", "Strg+Z", 26 }, { "Ausschneiden", "Strg+X", 24 }, { "Kopieren", "Strg+C", 3 },
    { "Einfügen", "Strg+V", 22 }, { "Alles markieren", "Strg+A", 1 }, { 0, 0, 0 }
};
#define CTX_CMD 256
static const CtxItem g_ctx_icon[] = { { "Öffnen", "", CTX_CMD + C_IOPEN }, { "Umbenennen ...", "", CTX_CMD + C_IREN }, { "Symbol entfernen", "", CTX_CMD + C_IDEL }, { 0, 0, 0 } };
static const CtxItem g_ctx_desk[] = { { "Neues Symbol ...", "", CTX_CMD + C_DNEW }, { "Symbole aufräumen", "", CTX_CMD + C_DGRID }, { "Zustand sichern", "", CTX_CMD + C_SNOW }, { "Einstellungen", "", CTX_CMD + C_SETTINGS }, { 0, 0, 0 } };
static const CtxItem *g_ctx = g_ctx_edit;
static int g_ctx_n = 5, g_ctx_icon_id = -1;
#define CTX_W 216
#define CTX_ROW 24

static void draw_context_menu(int32_t mx, int32_t my) {
    if (!g_ctx_open) return;
    uint32_t h = (uint32_t)(g_ctx_n * CTX_ROW + 6);
    fb_fill_rect((uint32_t)g_ctx_x + 4, (uint32_t)g_ctx_y + 4, CTX_W, h, 0x02050E);
    fb_fill_rect((uint32_t)g_ctx_x, (uint32_t)g_ctx_y, CTX_W, h, 0x111C31);
    fb_draw_rect((uint32_t)g_ctx_x, (uint32_t)g_ctx_y, CTX_W, h, th_accent());
    for (int i = 0; i < g_ctx_n; ++i) {
        int32_t y = g_ctx_y + 3 + i * CTX_ROW;
        if (point_in_rect(mx, my, g_ctx_x, y, CTX_W, CTX_ROW))
            fb_fill_rect((uint32_t)(g_ctx_x + 2), (uint32_t)y, CTX_W - 4, CTX_ROW, COL_BTN_HOVER);
        fb_draw_text_scaled((uint32_t)(g_ctx_x + 12), (uint32_t)(y + 8), COL_TEXT, 0, 1, 1, g_ctx[i].label);
        fb_draw_text_scaled((uint32_t)(g_ctx_x + CTX_W - 60), (uint32_t)(y + 8), COL_MUTED, 0, 1, 1, g_ctx[i].key);
    }
}

static void context_menu_open(int32_t mx, int32_t my) {
    int id = -1, mw;
    MenuBar *mb = open_menu(&mw);
    if (mb) mb->open = 0;
    g_ctx_open = 0;
    if (g_dlg_open || my < TOPBAR_H || my >= (int32_t)g_scr_h - DOCK_H - DOCK_MARGIN) return;
    if (g_start_menu_open) { /* a program from the list onto the desktop */
        for (int i = 0; i < APP_N; ++i)
            if (point_in_rect(mx, my, 24 + (i % 4) * 136, TOPBAR_H + 48 + (i / 4) * 52, 128, 46)) {
                char t[24];
                ksnprintf(t, sizeof(t), "app:%s", g_apps[i].key);
                if (desk_new(t, -1, -1)) { char m[80]; ksnprintf(m, sizeof(m), "Symbol für %s liegt auf dem Desktop", g_apps[i].label); show_toast(m); }
                return;
            }
        return;
    }
    for (int zi = TOTAL_WINS - 1; zi >= 0 && id < 0; --zi) {
        int32_t x, y, w, h;
        if (!win_is_open(g_zorder[zi])) continue;
        win_get_rect(g_zorder[zi], &x, &y, &w, &h, 0);
        if (point_in_rect(mx, my, x, y, w, h)) id = g_zorder[zi];
    }
    if (id >= 0) { focus_window(id); g_ctx = g_ctx_edit; }
    else { g_ctx_icon_id = desk_hit(mx, my); g_ctx = g_ctx_icon_id >= 0 ? g_ctx_icon : g_ctx_desk; }
    for (g_ctx_n = 0; g_ctx[g_ctx_n].label; ) ++g_ctx_n;
    g_ctx_win = id;
    int32_t h = g_ctx_n * CTX_ROW + 6;
    g_ctx_x = mx + CTX_W > (int32_t)g_scr_w ? (int32_t)g_scr_w - CTX_W : mx;
    g_ctx_y = my + h > (int32_t)g_scr_h ? (int32_t)g_scr_h - h : my;
    g_ctx_open = 1;
}

/* Returns 1 if the click belonged to the menu */
static int context_menu_click(int32_t mx, int32_t my) {
    if (!g_ctx_open) return 0;
    g_ctx_open = 0;
    if (!point_in_rect(mx, my, g_ctx_x, g_ctx_y + 3, CTX_W, g_ctx_n * CTX_ROW)) return 1;
    int code = g_ctx[(my - g_ctx_y - 3) / CTX_ROW].code;
    if (code >= CTX_CMD) { menu_command(-1, code - CTX_CMD); return 1; }
    if (g_ctx_win < 0 || top_window() != g_ctx_win) return 1;
    if (g_ctx_win == WIN_TERM && code != 22) { /* Ctrl+C would stop the running program */
        if (code == 3 && !term_copy_marked()) show_toast("Erst Text mit der Maus markieren");
        return 1;
    }
    handle_key((char)code);
    return 1;
}

static void draw_toast(void) {
    if (!g_toast[0] || timer_uptime_ms() > g_toast_until) return;
    int32_t w = (int32_t)kstrlen(g_toast) * 8 + 28;
    if (w > (int32_t)g_scr_w - 16) w = (int32_t)g_scr_w - 16;
    int32_t x = (int32_t)g_scr_w - w - 8, y = TOPBAR_H + 8;
    fb_fill_round_rect(x, y, w, 32, 6, 0x12233D);
    fb_draw_round_rect(x, y, w, 32, 6, th_accent());
    fb_draw_text_scaled((uint32_t)(x + 14), (uint32_t)(y + 12), COL_TEXT, 0, 1, 1, g_toast);
}

static void handle_key(char c) {
    int foc = top_window(), mw;
    if (g_dlg_open) { icon_dialog_key(c); return; }
    MenuBar *mb = open_menu(&mw);
    if (mb) {
        int k = mb_key(mb, (uint8_t)c);
        if (k > 0) menu_command(mw, k);
        return;
    }
    if ((uint8_t)c == PS2_KEY_F10 && foc < WIN_COUNT) {
        if (foc >= 0 && window_menu(foc)) { place_menu(foc); (void)mb_key(&g_mbar[foc], (uint8_t)c); }
        else { place_top_menu(); (void)mb_key(&g_topmenu, (uint8_t)c); }
        return;
    }
    if (foc >= WIN_COUNT) {
        uwin_push_key(foc - WIN_COUNT, (uint32_t)(uint8_t)c);
        return;
    }
    if (foc == WIN_IDE) { apps_key_ide(c); return; }
    if (foc == WIN_NOTES) { notes_key(c); return; }
    c = ps2_plain_key(c);
    if ((uint8_t)c >= 0x80 && (uint8_t)c < 0xA0) return; /* zoom keys are for programs only */
    if (foc == WIN_BROWSER) { apps_key_browser(c); return; }
    if (foc == WIN_GEMINI) { apps_key_gemini(c); return; }
    if (foc == WIN_FILES && g_files_edit_mode != 0) {
        if (g_files_edit_mode == 3) {
            if (c == '\n') files_confirm_delete();
            else if (c == 27) {
                g_files_edit_mode = 0;
                g_files_delete_path[0] = '\0';
                ksnprintf(g_files_status, sizeof(g_files_status), "Abgebrochen");
            }
            return;
        }
        size_t len = kstrlen(g_files_input);
        if (c == '\n') {
            files_commit_edit();
        } else if (c == 27) {
            g_files_edit_mode = 0;
            ksnprintf(g_files_status, sizeof(g_files_status), "Abgebrochen");
        } else if (c == '\b' || c == 127) {
            while (len > 1 && ((uint8_t)g_files_input[len - 1] & 0xC0) == 0x80) --len;
            if (len > 0) g_files_input[len - 1] = '\0';
        } else if (c == 22) {
            char one[96];
            int n = clip_get(one, sizeof(one));
            for (int i = 0; i < n && one[i] >= ' ' && one[i] != '/' && len + 1 < sizeof(g_files_input); ++i) g_files_input[len++] = one[i];
            g_files_input[len] = '\0';
        } else if ((uint8_t)c >= 0xA0 && len + 2 < sizeof(g_files_input)) { /* umlauts as UTF-8 */
            g_files_input[len] = (char)(0xC0 | ((uint8_t)c >> 6));
            g_files_input[len + 1] = (char)(0x80 | ((uint8_t)c & 63));
            g_files_input[len + 2] = '\0';
        } else if (c >= 32 && c < 127 && c != '/' && !(c == ' ' && len == 0) && len + 1 < sizeof(g_files_input)) {
            g_files_input[len] = c;
            g_files_input[len + 1] = '\0';
        }
        return;
    }
    if (foc == WIN_FILES) {
        if (c == 3) { files_copy(); return; }
        if (c == 22) { files_paste(); return; }
        if (c == '\n') { files_open_selected(); return; }
        if ((uint8_t)c == PS2_KEY_DOWN || (uint8_t)c == PS2_KEY_UP) {
            files_refresh();
            g_files_sel += ((uint8_t)c == PS2_KEY_DOWN) ? 1 : -1;
            if (g_files_sel >= g_fcount) g_files_sel = g_fcount - 1;
            if (g_files_sel < 0) g_files_sel = 0;
            if (g_files_sel < g_files_scroll) g_files_scroll = g_files_sel;
            int rows = (g_wins[WIN_FILES].h - MB_H - TITLEBAR_H - 8 - 30 - 34) / 24;
            if (rows > 0 && g_files_sel >= g_files_scroll + rows) g_files_scroll = g_files_sel - rows + 1;
            return;
        }
    }

    if (!win_is_open(WIN_TERM)) focus_window(WIN_TERM);

    uint32_t fg = term_get_fg_pid();
    if (c == 3 && term_copy_marked()) return;
    if (c == 22) { term_paste(fg != 0); return; }
    if (fg != 0) {
        if (c == 3) {
            term_append_str("^C\n", NULL);
            g_term_input_len = 0; g_term_input[0] = '\0';
            sched_request_exit(fg); term_set_fg_pid(0);
            return;
        }
        if (c == 4) { term_in_push(4); return; }
        if (c == '\n') {
            g_term_input[g_term_input_len] = '\0';
            term_append_str(g_term_input, NULL);
            term_append_str("\n", NULL);
            term_in_push_str(g_term_input);
            term_in_push('\n');
            g_term_input_len = 0; g_term_input[0] = '\0';
        } else if (c == '\b' || c == 127) {
            if (g_term_input_len > 0) { g_term_input_len--; g_term_input[g_term_input_len] = '\0'; }
        } else if (c >= 32 && c < 127) {
            if (g_term_input_len + 1 < INPUT_CAP) { g_term_input[g_term_input_len++] = c; g_term_input[g_term_input_len] = '\0'; }
        }
        return;
    }

    if (c == '\n') {
        char prompt_line[200];
        ksnprintf(prompt_line, sizeof(prompt_line), "root@marinios:%s$ %s\n", g_shell.cwd, g_term_input);
        term_append_str(prompt_line, NULL);

        g_term_input[g_term_input_len] = '\0';
        if (g_term_input_len > 0) {
            if (g_cmd_hist_count == CMD_HIST_MAX) {
                for (int i = 1; i < CMD_HIST_MAX; i++) kstrncpy(g_cmd_hist[i - 1], g_cmd_hist[i], INPUT_CAP);
                g_cmd_hist_count--;
            }
            kstrncpy(g_cmd_hist[g_cmd_hist_count++], g_term_input, INPUT_CAP);
        }
        g_cmd_hist_pos = g_cmd_hist_count;

        shell_exec(&g_shell, g_term_input);
        g_term_input_len = 0; g_term_input[0] = '\0';
    } else if ((uint8_t)c == PS2_KEY_UP) {
        if (g_cmd_hist_pos > 0) {
            g_cmd_hist_pos--;
            kstrncpy(g_term_input, g_cmd_hist[g_cmd_hist_pos], INPUT_CAP);
            g_term_input_len = (int)kstrlen(g_term_input);
        }
    } else if ((uint8_t)c == PS2_KEY_DOWN) {
        if (g_cmd_hist_pos + 1 < g_cmd_hist_count) {
            g_cmd_hist_pos++;
            kstrncpy(g_term_input, g_cmd_hist[g_cmd_hist_pos], INPUT_CAP);
            g_term_input_len = (int)kstrlen(g_term_input);
        } else {
            g_cmd_hist_pos = g_cmd_hist_count;
            g_term_input_len = 0; g_term_input[0] = '\0';
        }
    } else if (c == 3) {
        if (g_term_input_len > 0) {
            (void)clip_set(g_term_input, (size_t)g_term_input_len);
        } else {
            for (int li = g_term_line_count - 1; li >= 0; --li) {
                if (g_term_lines[li][0]) {
                    (void)clip_set(g_term_lines[li], kstrlen(g_term_lines[li]));
                    break;
                }
            }
        }
    } else if (c == '\b' || c == 127) {
        if (g_term_input_len > 0) { g_term_input_len--; g_term_input[g_term_input_len] = '\0'; }
    } else if (c >= 32 && c < 127) {
        if (g_term_input_len + 1 < INPUT_CAP) { g_term_input[g_term_input_len++] = c; g_term_input[g_term_input_len] = '\0'; }
    }
}

static void open_folder(const char *dir) { files_go(dir); focus_window(WIN_FILES); }

static void desk_open(int i) {
    const DeskIcon *d = desk_get(i);
    if (!d) return;
    const AppDef *a = find_app(d->target);
    if (a) launch_action(a->action, 0);
    else if (is_web(d->target)) launch_browser(d->target);
    else open_path(d->target, 0);
}

/* 1 if the picture must be drawn because the pointer entered or left an icon */
static int desk_hover(int32_t mx, int32_t my) {
    static int last = -1;
    int now = desk_hit(mx, my), r = now != last;
    last = now;
    return r;
}

static int window_at(int32_t mx, int32_t my) {
    for (int zi = TOTAL_WINS - 1; zi >= 0; --zi) {
        int32_t x, y, w, h;
        if (!win_is_open(g_zorder[zi])) continue;
        win_get_rect(g_zorder[zi], &x, &y, &w, &h, 0);
        if (point_in_rect(mx, my, x, y, w, h)) return g_zorder[zi];
    }
    return -1;
}

/* Moving icons, and pulling a file from the explorer to the desktop */
static void desk_pointer(int32_t mx, int32_t my, uint32_t btn, uint32_t prev) {
    int32_t ddx = mx - g_di_mx, ddy = my - g_di_my;
    if (g_di_press >= 0) {
        if ((btn & 1) && (ddx > 4 || ddx < -4 || ddy > 4 || ddy < -4)) g_di_moving = 1;
        if (!(btn & 1)) {
            int i = g_di_press, moved = g_di_moving;
            g_di_press = -1;
            g_di_moving = 0;
            if (moved) { desk_drop(i, mx - g_di_dx, my - g_di_dy, g_desk_snap); desk_save(); }
            else if (prev & 1) desk_open(i);
        }
    }
    if (g_fdrag >= 0 && !(btn & 1)) {
        int32_t fx = mx - g_fdrag_x, fy = my - g_fdrag_y;
        int dragged = fx > 8 || fx < -8 || fy > 8 || fy < -8;
        g_fdrag = -1;
        if (!dragged && g_fdrag_open) {
            open_path(g_fdrag_path, 0);
        } else if (dragged && window_at(mx, my) < 0 && my > TOPBAR_H) {
            if (!desk_new(g_fdrag_path, mx - DESK_CELL_W / 2, my - 20))
                ksnprintf(g_files_status, sizeof(g_files_status), "Desktop-Symbol konnte nicht erstellt werden");
        } else if (dragged && window_at(mx, my) == WIN_FILES) {
            const GuiWindow inner = content_win(WIN_FILES);
            files_refresh();
            int target = files_row_at(&inner, mx, my);
            if (target >= 0 && g_fitems[target].type == VFS_DIR &&
                files_path_fits(g_files_cwd, g_fitems[target].name)) {
                char dir[PATH_CAP];
                files_join_path(g_files_cwd, g_fitems[target].name, dir, sizeof(dir));
                files_copy_to(g_fdrag_path, dir);
            } else {
                ksnprintf(g_files_status, sizeof(g_files_status), "Datei auf einen Ordner ziehen");
            }
        }
    }
}

static void draw_menu_popups(void) {
    int mw;
    int32_t mx, my;
    uint8_t b;
    MenuBar *mb = open_menu(&mw);
    if (mb) {
        if (mw >= 0) place_menu(mw); else place_top_menu();
        g_state_win = mw;
        mb_draw_popup(mb, 0);
    }
    ps2_mouse_get_state(&mx, &my, &b);
    if (g_di_moving && desk_get(g_di_press)) draw_desk_icon(desk_get(g_di_press), mx - g_di_dx, my - g_di_dy, 1);
    if (g_fdrag >= 0 && g_fdrag < g_fcount && (b & 1)) {
        IconKind k;
        uint32_t c;
        icon_look(g_fitems[g_fdrag].name, &k, &c);
        draw_app_icon(mx - 14, my - 14, g_fitems[g_fdrag].type == VFS_DIR ? ICO_FILES : k, c);
    }
}

/* ---- state of the system: files, settings, icons, windows ---- */
static int      g_st_place = -1;           /* chosen place: 0 /disk, 1..3 USB sticks, 4 /intern; -1 = none */
static int      g_st_auto = 1;             /* save by itself */
static int      g_st_live = 0;             /* the place holds our own state and may be overwritten */
static uint32_t g_st_id = 0;               /* recognizes our own file */
static uint32_t g_st_files = 0;            /* change counters at the last save */
static uint32_t g_st_ui = 0;
static uint64_t g_st_saved_ms = 0, g_st_changed_ms = 0, g_st_cost_ms = 0;
static int      g_st_ask_off = 0, g_st_ask_load = 0, g_st_ask_open = 0;
static struct { int pid; int32_t x, y, w, h; int min, max; } g_st_prog[MAX_USER_WINS];

#define PLACES 5
static int place_volume(int place) { return place == 0 ? fat32_disk_volume() : place == 4 ? 0 : place; }
static int place_there(int place) { return place >= 0 && fat32v_is_mounted(place_volume(place)) && !(place == 4 && fat32_disk_volume() == 0); }
static int place_ready(int place) { return place_there(place) && fat32v_writable(place_volume(place)); } /* may be written */
static const char *place_name(int place) { return place == 0 ? "/disk" : place == 4 ? "/intern" : usbvol_path(place - 1); }

#define CFG_CAP 8192
static void cfg_add(char *o, const char *fmt, ...) {
    size_t n = kstrlen(o);
    va_list a;
    va_start(a, fmt);
    if (n + 1 < CFG_CAP) kvsnprintf(o + n, CFG_CAP - n, fmt, a);
    va_end(a);
}

/* Everything besides the files as text. with_time: also what changes without the user doing anything */
static void state_text(char *o, int with_time) {
    o[0] = '\0';
    if (with_time) cfg_add(o, "id=%u\ntime=%lld\n", g_st_id, (long long)rtc_read_unix());
    cfg_add(o, "auto=%d\nsnap=%d\ntheme=%d\nkeymap=%d\nscreen=%u %u\n", g_st_auto, g_desk_snap, g_theme_id, (int)ps2_get_keymap(),
            (unsigned)g_scr_w, (unsigned)g_scr_h);
    cfg_add(o, "ide=%s\nnotes=%s\nfiles=%s\n", apps_ide_path(), g_notes_path, g_files_cwd);
    for (int zi = 0; zi < TOTAL_WINS; ++zi) { /* from back to front */
        int id = g_zorder[zi];
        int32_t x, y, w, h;
        if (id < WIN_COUNT) {
            const GuiWindow *g = &g_wins[id];
            cfg_add(o, "win=%d %d %d %d %d %d %d %d %d %d %d %d\n", id, g->x, g->y, g->w, g->h, g->open, g->minimized, g->maximized,
                    g->rx, g->ry, g->rw, g->rh);
            continue;
        }
        UserWinSlot *uw = uwin_get_slot(id - WIN_COUNT);
        const char *path, *arg;
        if (!uw || !uw->active || elf_exec_info((int)uw->owner_pid, &path, &arg) != 0 || kstrncmp(path, "/bin/", 5) != 0 || ends_with(path, "/py.elf")) continue;
        win_get_rect(id, &x, &y, &w, &h, 0);
        if (uw->maximized && uw->rw > 0) { x = uw->rx; y = uw->ry; w = uw->rw; h = uw->rh; }
        cfg_add(o, "prog=%d %d %d %d %d %d %s\t%s\n", x, y, w, h, uw->minimized, uw->maximized, path, arg);
    }
}

static uint32_t text_sum(const char *t) {
    uint32_t h = 2166136261u;
    for (; *t; ++t) h = (h ^ (uint8_t)*t) * 16777619u;
    return h;
}

static uint32_t ui_sum(void) {
    static char t[CFG_CAP];
    state_text(t, 0);
    return text_sum(t);
}

static int state_write(void) {
    static char t[CFG_CAP];
    size_t ide_n = 0, bytes = 0;
    if (!place_ready(g_st_place)) return -1;
    desk_save();
    if (!g_st_id) g_st_id = ((uint32_t)rtc_read_unix() ^ (uint32_t)(timer_uptime_ms() * 2654435761u)) | 1u;
    state_text(t, 1);
    StateExtra ex[3];
    int n = 0;
    ex[n++] = (StateExtra){ "system.cfg", t, kstrlen(t) };
    const char *ide = apps_ide_unsaved(&ide_n);
    if (ide) ex[n++] = (StateExtra){ "ide.txt", ide, ide_n };
    if (te_dirty(&g_notes)) ex[n++] = (StateExtra){ "notes.txt", g_notes.b, (size_t)g_notes.n };
    uint32_t files = vfs_memory_changes();
    uint64_t t0 = timer_uptime_ms();
    int rc = state_save(place_volume(g_st_place), ex, n, &bytes);
    g_st_saved_ms = timer_uptime_ms();
    g_st_cost_ms = g_st_saved_ms - t0;
    if (rc == 0) { g_st_files = files; g_st_ui = ui_sum(); g_st_live = 1; }
    return rc;
}

static void state_save_now(int place) {
    char m[140];
    if (place < 0) { /* the stick we were started from, else the first drive; never a foreign built-in disk */
        for (int i = 0; i < 4 && place < 0; ++i) if (place_ready(i) && place_volume(i) == fat32_boot_volume()) place = i;
        for (int i = 0; i < 4 && place < 0; ++i) if (place_ready(i)) place = i;
        if (place < 0) { show_toast("Kein Laufwerk da: USB-Stick (FAT32) anstecken oder MariniOS vom USB-Image starten"); return; }
    }
    if (!place_ready(place)) {
        ksnprintf(m, sizeof(m), place_there(place) ? "%s ist schreibgeschützt" : "%s ist nicht da", place_name(place));
        show_toast(m);
        return;
    }
    g_st_place = place;
    int rc = state_write();
    if (rc == 0) ksnprintf(m, sizeof(m), "Zustand gesichert auf %s%s", place_name(place), g_st_auto ? " - wird ab jetzt von selbst aktuell gehalten" : "");
    else if (rc == -2) ksnprintf(m, sizeof(m), "Nicht gesichert: zu viele Daten für den Speicher");
    else ksnprintf(m, sizeof(m), "NICHT gesichert: %s ist voll oder schreibgeschützt", place_name(place));
    show_toast(m);
}

static const char *next_num(const char *p, int32_t *v) {
    int neg = 0;
    *v = 0;
    while (*p == ' ') ++p;
    if (*p == '-') { neg = 1; ++p; }
    while (*p >= '0' && *p <= '9' && *v < 100000000) *v = *v * 10 + (*p++ - '0');
    if (neg) *v = -*v;
    return p;
}

static uint32_t cfg_u32(const char *t, const char *key) {
    size_t kl = kstrlen(key);
    for (; *t; ) {
        if (kstrncmp(t, key, kl) == 0) {
            uint32_t v = 0;
            for (t += kl; *t >= '0' && *t <= '9'; ++t) v = v * 10u + (uint32_t)(*t - '0');
            return v;
        }
        while (*t && *t != '\n') ++t;
        if (*t) ++t;
    }
    return 0;
}

static void apply_window(const char *p) {
    int32_t v[12];
    for (int i = 0; i < 12; ++i) p = next_num(p, &v[i]);
    if (v[0] < 0 || v[0] >= WIN_COUNT) return;
    GuiWindow *g = &g_wins[v[0]];
    int32_t bottom = (int32_t)(g_scr_h - DOCK_H - DOCK_MARGIN - 4);
    if (v[3] >= 300 && v[4] >= 180 && v[3] <= (int32_t)g_scr_w && v[4] <= bottom) {
        g->x = v[1]; g->y = v[2]; g->w = v[3]; g->h = v[4];
        if (g->x + g->w > (int32_t)g_scr_w) g->x = (int32_t)g_scr_w - g->w;
        if (g->y + g->h > bottom) g->y = bottom - g->h;
        if (g->x < 0) g->x = 0;
        if (g->y < TOPBAR_H + 2) g->y = TOPBAR_H + 2;
        g->rx = v[8]; g->ry = v[9]; g->rw = v[10]; g->rh = v[11];
        g->maximized = v[7] != 0;
    }
    if (v[5]) focus_window(v[0]); /* in the saved order */
    g->open = v[5] != 0;
    g->minimized = v[6] != 0;
}

static void start_program(const char *p) {
    int32_t v[6];
    char path[96], arg[200];
    size_t n = 0;
    int slot = -1;
    for (int i = 0; i < 6; ++i) p = next_num(p, &v[i]);
    while (*p == ' ') ++p;
    while (*p && *p != '\t' && n + 1 < sizeof(path)) path[n++] = *p++;
    path[n] = '\0';
    kstrncpy(arg, *p == '\t' ? p + 1 : "", sizeof(arg));
    for (int i = 0; i < MAX_USER_WINS && slot < 0; ++i) if (!g_st_prog[i].pid) slot = i;
    if (slot < 0 || kstrncmp(path, "/bin/", 5) != 0 || vfs_stat(path, 0, 0) != 0) return;
    char name[24];
    kstrncpy(name, path + 5, sizeof(name));
    for (char *q = name; *q; ++q) if (*q == '.') { *q = '\0'; break; }
    const char *av[2] = { path, arg };
    int pid = elf_exec_args(path, name, arg[0] ? 2 : 1, av);
    if (pid <= 0) return;
    g_st_prog[slot].pid = pid;
    g_st_prog[slot].x = v[0]; g_st_prog[slot].y = v[1]; g_st_prog[slot].w = v[2]; g_st_prog[slot].h = v[3];
    g_st_prog[slot].min = v[4]; g_st_prog[slot].max = v[5];
}

/* A program started from the saved state has opened its window: put it where it was */
static void state_place_program(int slot) {
    UserWinSlot *uw = uwin_get_slot(slot);
    for (int i = 0; uw && i < MAX_USER_WINS; ++i) {
        if (!g_st_prog[i].pid || (uint32_t)g_st_prog[i].pid != uw->owner_pid) continue;
        int32_t x = g_st_prog[i].x, y = g_st_prog[i].y, w = g_st_prog[i].w, h = g_st_prog[i].h;
        int32_t bottom = (int32_t)(g_scr_h - DOCK_H - DOCK_MARGIN - 4);
        if (w > (int32_t)g_scr_w) w = (int32_t)g_scr_w;
        if (h > bottom - TOPBAR_H - 2) h = bottom - TOPBAR_H - 2;
        win_set_rect(WIN_COUNT + slot, x, y, w, h);
        if (uw->x + uw->vw + 4 > (int32_t)g_scr_w) uw->x = (int32_t)g_scr_w - uw->vw - 4;
        if (uw->y + uw->vh + TITLEBAR_H + 2 > bottom) uw->y = bottom - uw->vh - TITLEBAR_H - 2;
        if (uw->x < 0) uw->x = 0;
        if (uw->y < TOPBAR_H + 2) uw->y = TOPBAR_H + 2;
        if (g_st_prog[i].max) toggle_maximize(WIN_COUNT + slot);
        uw->minimized = g_st_prog[i].min;
        g_st_prog[i].pid = 0;
    }
}

static void restore_text(TextEd *t, const char *s, size_t n) {
    if (s && te_set(t, s, (int)n)) t->saved_at = -1;
}

/* Reads the state from a place; 0 = done */
static int state_load(int place) {
    static char t[CFG_CAP];
    if (!place_there(place) || state_open(place_volume(place)) != 0) return -1;
    const char *c = state_extra("system.cfg", 0);
    if (!c) { state_close(); return -1; }
    kstrncpy(t, c, sizeof(t));
    int files = state_restore_files();
    size_t ide_n = 0, notes_n = 0;
    const char *ide = state_extra("ide.txt", &ide_n), *notes = state_extra("notes.txt", &notes_n);

    uint32_t sw = 0, sh = 0;
    for (char *p = t; *p; ) {
        char *e = p;
        while (*e && *e != '\n') ++e;
        char old = *e;
        *e = '\0';
        int32_t v = 0, v2 = 0;
        if (kstrncmp(p, "auto=", 5) == 0) { (void)next_num(p + 5, &v); g_st_auto = v != 0; }
        else if (kstrncmp(p, "snap=", 5) == 0) { (void)next_num(p + 5, &v); g_desk_snap = v != 0; }
        else if (kstrncmp(p, "theme=", 6) == 0) { (void)next_num(p + 6, &v); if (v >= 0 && v < 3) g_theme_id = v; }
        else if (kstrncmp(p, "keymap=", 7) == 0) { (void)next_num(p + 7, &v); ps2_set_keymap(v ? KEYMAP_DE : KEYMAP_US); }
        else if (kstrncmp(p, "screen=", 7) == 0) {
            (void)next_num(next_num(p + 7, &v), &v2);
            sw = (uint32_t)v; sh = (uint32_t)v2;
            if (sw >= 800 && sh >= 600 && sw <= 1920 && sh <= 1080 && (sw != g_scr_w || sh != g_scr_h) && fb_can_resize() &&
                fb_set_mode(sw, sh, 0) == 0) fb_get_info(&g_scr_w, &g_scr_h, NULL, NULL);
        }
        else if (kstrncmp(p, "ide=", 4) == 0) apps_ide_restore(p + 4, ide, ide_n);
        else if (kstrncmp(p, "notes=", 6) == 0) { te_mark_saved(&g_notes); notes_load_file(p + 6); restore_text(&g_notes, notes, notes_n); }
        else if (kstrncmp(p, "files=", 6) == 0) { if (vfs_stat(p + 6, 0, 0) == 0) files_go(p + 6); }
        else if (kstrncmp(p, "win=", 4) == 0) apply_window(p + 4);
        else if (kstrncmp(p, "prog=", 5) == 0) start_program(p + 5);
        *e = old;
        p = *e ? e + 1 : e;
    }
    g_st_id = cfg_u32(t, "id=");
    state_close();
    desk_load();
    g_st_place = place_ready(place) ? place : -1; /* from a locked disk: read only */
    g_st_live = g_st_place >= 0;
    g_st_files = vfs_memory_changes();
    g_st_ui = ui_sum();
    g_st_saved_ms = timer_uptime_ms();
    serial_printf("[STATE] loaded from %s: %d file(s)\n", place_name(place), files);
    return 0;
}

/* Our own file on that place? Only then it may be overwritten without asking. */
static int is_ours(int place) {
    int d;
    if (fat32v_stat(place_volume(place), STATE_FILE, &d, 0) != 0) return 1; /* none there */
    if (state_open(place_volume(place)) != 0) return 0;
    const char *c = state_extra("system.cfg", 0);
    int ours = c && g_st_id && cfg_u32(c, "id=") == g_st_id;
    state_close();
    return ours;
}

/* At start: the newest state that lies on a drive */
static void state_boot(void) {
    int best = -1;
    uint32_t best_t = 0;
    for (int i = 0; i < 4; ++i) {
        if (!place_ready(i) || (i > 0 && place_volume(i) == place_volume(0) && place_ready(0))) continue;
        if (state_open(place_volume(i)) != 0) continue;
        const char *c = state_extra("system.cfg", 0);
        uint32_t tm = c ? cfg_u32(c, "time=") : 0;
        if (best < 0 || tm > best_t) { best = i; best_t = tm; }
        state_close();
    }
    if (best >= 0 && state_load(best) == 0) {
        char m[100];
        ksnprintf(m, sizeof(m), "Gesicherter Zustand von %s geladen", place_name(best));
        show_toast(m);
    } else {
        g_st_files = vfs_memory_changes();
        g_st_ui = ui_sum();
    }
}

/* Once per round of the main loop; returns 1 if there is a new message */
static int state_tick(void) {
    static uint64_t last_look = 0;
    static uint32_t seen = 0;
    uint64_t now = timer_uptime_ms();
    if (now - last_look < 1000) return 0;
    last_look = now;
    if (g_st_place >= 0 && !place_ready(g_st_place)) { g_st_live = 0; return 0; }
    if (g_st_place < 0) return 0;
    if (!g_st_live) { /* the drive came back */
        if (!g_st_auto) return 0;
        if (!is_ours(g_st_place)) {
            char m[140];
            ksnprintf(m, sizeof(m), "Auf %s liegt ein anderer Zustand. Menü Sichern: laden oder mit Jetzt sichern ersetzen", place_name(g_st_place));
            g_st_place = -1;
            show_toast(m);
            return 1;
        }
        g_st_live = 1;
    }
    if (!g_st_auto) return 0;
    uint32_t files = vfs_memory_changes();
    if (files != seen) { seen = files; g_st_changed_ms = now; }
    uint64_t rest = g_st_cost_ms * 20 > 5000 ? g_st_cost_ms * 20 : 5000; /* large states less often */
    int due = 0;
    if (files != g_st_files) due = (now - g_st_changed_ms >= 5000 && now - g_st_saved_ms >= rest) || now - g_st_saved_ms >= 60000 + rest;
    else if (now - g_st_saved_ms >= 60000) due = ui_sum() != g_st_ui;
    if (!due) return 0;
    int rc = state_write();
    if (rc != 0) {
        g_st_auto = 0;
        show_toast("Automatisches Sichern fehlgeschlagen und abgeschaltet (Laufwerk voll oder schreibgeschützt?)");
        return 1;
    }
    return 0;
}

/* A stick is about to be ejected (menu or 'usb eject'): bring the state on it up to date */
static void state_before_eject(int i) {
    if (g_st_auto && g_st_live && place_ready(g_st_place) && place_volume(g_st_place) == i + 1 &&
        (vfs_memory_changes() != g_st_files || ui_sum() != g_st_ui)) (void)state_write();
}

/* Runs before power off and restart */
static void state_before_off(void) {
    if (g_st_auto && g_st_live && place_ready(g_st_place) &&
        (vfs_memory_changes() != g_st_files || ui_sum() != g_st_ui)) (void)state_write();
    for (int i = 0; i < XHCI_MAX_MSC; ++i) (void)usbvol_eject(i);
}

/* ---- all menu commands ---- */
static int menu_state(int cmd) {
    int w = g_state_win;
    if (cmd >= C_THEME && cmd < C_THEME + 3) return g_theme_id == cmd - C_THEME ? MB_CHECK : 0;
    if (cmd == C_KEYDE) return ps2_get_keymap() == KEYMAP_DE ? MB_CHECK : 0;
    if (cmd == C_KEYUS) return ps2_get_keymap() == KEYMAP_US ? MB_CHECK : 0;
    if (cmd >= C_RES && cmd < C_RES + 6) return (g_scr_w == g_res[cmd - C_RES][0] && g_scr_h == g_res[cmd - C_RES][1] ? MB_CHECK : 0) | (fb_can_resize() ? 0 : MB_OFF);
    if (cmd == C_DSNAP) return g_desk_snap ? MB_CHECK : 0;
    if (cmd == C_SAUTO) return g_st_auto ? MB_CHECK : 0;
    if (cmd >= C_SPLACE && cmd < C_SPLACE + 5) {
        int i = cmd - C_SPLACE;
        return (g_st_place >= 0 && place_volume(g_st_place) == place_volume(i) ? MB_CHECK : 0) | (place_ready(i) ? 0 : MB_OFF);
    }
    if (cmd == C_SUNLOCK) return !fat32v_is_mounted(0) ? MB_OFF : fat32v_writable(0) ? MB_CHECK : 0;
    if (cmd == C_SLOAD) { for (int i = 0; i < PLACES; ++i) if (place_there(i)) return 0; return MB_OFF; }
    if (cmd >= C_GO && cmd < C_GO + 9) return (cmd == C_GO + 8 ? !place_there(4) : cmd - C_GO >= 5 && !usbvol_mounted(cmd - C_GO - 5)) ? MB_OFF : kstrcmp(g_files_cwd, g_files_roots[cmd - C_GO]) == 0 ? MB_CHECK : 0;
    if (w == WIN_FILES) {
        if (cmd == C_FEJECT) { for (int i = 0; i < 3; ++i) if (usbvol_mounted(i)) return 0; return MB_OFF; }
        if (cmd == C_PASTE) return clip_len() ? 0 : MB_OFF;
        if (cmd == C_FOPEN || cmd == C_FEDIT || cmd == C_FREN || cmd == C_FDEL || cmd == C_FDESK || cmd == C_COPY) return files_selected() ? 0 : MB_OFF;
    }
    if (w == WIN_NOTES) {
        if (cmd == C_UNDO) return g_notes.at ? 0 : MB_OFF;
        if (cmd == C_REDO) return g_notes.at < g_notes.ops ? 0 : MB_OFF;
        if (cmd == C_PASTE) return clip_len() ? 0 : MB_OFF;
    }
    if (w == WIN_TERM && cmd == C_COPY) return g_ts_on ? 0 : MB_OFF;
    return w >= 0 ? apps_command_state(w, cmd) : 0;
}

static void files_command(int cmd) {
    if (g_files_edit_mode == 3) {
        ksnprintf(g_files_status, sizeof(g_files_status), "Löschen zuerst bestätigen oder abbrechen");
        return;
    }
    VfsItem *it = files_selected();
    char full[PATH_CAP];
    if (it) files_join_path(g_files_cwd, it->name, full, sizeof(full));
    if (cmd == C_FOPEN) files_open_selected();
    else if (cmd == C_FEDIT && it) open_path(full, it->type == VFS_FILE);
    else if (cmd == C_FDESK && it) { if (desk_new(full, -1, -1)) ksnprintf(g_files_status, sizeof(g_files_status), "Symbol liegt auf dem Desktop: %s", it->name); }
    else if (cmd == C_FMKDIR) {
        g_files_edit_mode = 1;
        kstrncpy(g_files_input, "neu", sizeof(g_files_input));
        ksnprintf(g_files_status, sizeof(g_files_status), "Ordnernamen eintippen, dann Enter");
    } else if (cmd == C_FREN) {
        if (it && it->type == VFS_FILE && kstrlen(it->name) < sizeof(g_files_input)) {
            g_files_edit_mode = 2;
            kstrncpy(g_files_input, it->name, sizeof(g_files_input));
            ksnprintf(g_files_status, sizeof(g_files_status), "Neuen Namen eintippen, dann Enter");
        } else ksnprintf(g_files_status, sizeof(g_files_status), "Umbenennen geht nur bei Dateien");
    } else if (cmd == C_FDEL) files_delete();
    else if (cmd == C_FEJECT) {
        int i = usbvol_from_path(g_files_cwd);
        for (int k = 0; i < 0 && k < 3; ++k) if (usbvol_mounted(k)) i = k;
        if (i >= 0) {
            files_eject(i);
        }
    }
    else if (cmd == C_GOUP) files_up();
    else if (cmd >= C_GO && cmd < C_GO + 9) files_go(g_files_roots[cmd - C_GO]);
    else if (cmd == C_COPY) files_copy();
    else if (cmd == C_PASTE) files_paste();
}

static void menu_command(int win, int cmd) {
    if (cmd != C_POWEROFF && cmd != C_REBOOT) g_st_ask_off = 0;
    if (cmd != C_SLOAD) g_st_ask_load = 0;
    if (cmd != C_SUNLOCK) g_st_ask_open = 0;
    if (cmd >= C_THEME && cmd < C_THEME + 3) { g_theme_id = cmd - C_THEME; save_os_cfg(); return; }
    if (cmd == C_KEYDE || cmd == C_KEYUS) { ps2_set_keymap(cmd == C_KEYDE ? KEYMAP_DE : KEYMAP_US); save_os_cfg(); return; }
    if (cmd >= C_RES && cmd < C_RES + 6) {
        const uint32_t *r = g_res[cmd - C_RES];
        if (fb_set_mode(r[0], r[1], 1) == 0) { g_scr_w = r[0]; g_scr_h = r[1]; save_os_cfg(); }
        else show_toast("Diese Auflösung geht hier nicht");
        return;
    }
    if (cmd >= C_SPLACE && cmd < C_SPLACE + 5) { state_save_now(cmd - C_SPLACE); return; }
    switch (cmd) {
    case C_SETTINGS: focus_window(WIN_HW); return;
    case C_ABOUT: focus_window(WIN_HW); show_toast("MariniOS: Projekt- und Kompilierungsinformationen"); return;
    case C_REBOOT: case C_POWEROFF:
        if (!(g_st_auto && g_st_live) && vfs_memory_changes() != g_st_files && g_st_ask_off != cmd) {
            g_st_ask_off = cmd;
            show_toast("Änderungen sind nicht gesichert (Menü Sichern). Nochmal wählen = trotzdem");
            return;
        }
        if (cmd == C_REBOOT) sys_reboot(); else sys_shutdown();
        return;
    case C_DNEW:
        if (win < 0 && g_ctx == g_ctx_desk && g_ctx_win < 0) icon_dialog_open(1, -1, g_ctx_x, g_ctx_y);
        else icon_dialog_open(1, -1, -1, -1);
        return;
    case C_DGRID: desk_arrange(); desk_save(); return;
    case C_DSNAP: g_desk_snap = !g_desk_snap; return;
    case C_DDEFAULT: desk_defaults(); desk_save(); return;
    case C_IOPEN: desk_open(g_ctx_icon_id); return;
    case C_IREN: if (desk_get(g_ctx_icon_id)) icon_dialog_open(2, g_ctx_icon_id, -1, -1); return;
    case C_IDEL: desk_remove(g_ctx_icon_id); desk_save(); return;
    case C_SNOW: state_save_now(g_st_place); return;
    case C_SAUTO: g_st_auto = !g_st_auto; show_toast(g_st_auto ? "Automatisches Sichern ist an" : "Automatisches Sichern ist aus"); return;
    case C_SUNLOCK: {
        char lbl[16], m[160];
        uint64_t kib = 0;
        if (fat32v_writable(0)) { fat32_internal_lock(); show_toast("Interne Platte ist wieder schreibgeschützt"); return; }
        fat32v_get_info(0, lbl, sizeof(lbl), &kib, 0, 0, 0);
        if (!g_st_ask_open && fat32_internal_is_foreign_boot()) {
            show_toast("Das ist die Startpartition des Rechners (z. B. von Windows). Sie bleibt gesperrt");
            return;
        }
        if (!g_st_ask_open) {
            g_st_ask_open = 1;
            ksnprintf(m, sizeof(m), "Partition '%s' (%llu MB) auf der internen Platte zum Schreiben öffnen? Nochmal wählen = ja, bis zum Ausschalten",
                      lbl, (unsigned long long)(kib / 1024u));
            show_toast(m);
            return;
        }
        g_st_ask_open = 0;
        show_toast(fat32_internal_unlock() == 0 ? "Schreiben auf die interne Platte ist erlaubt, bis zum Ausschalten" : "Das geht mit dieser Platte nicht");
        return;
    }
    case C_SLOAD: {
        int from = place_there(g_st_place) ? g_st_place : -1, d;
        for (int i = 0; i < PLACES && from < 0; ++i) if (place_there(i) && fat32v_stat(place_volume(i), STATE_FILE, &d, 0) == 0) from = i;
        if (from < 0) { show_toast("Auf keinem Laufwerk liegt ein gesicherter Zustand"); return; }
        if (!g_st_ask_load) { g_st_ask_load = 1; show_toast("Ersetzt alle Dateien im Speicher durch den gesicherten Stand. Nochmal wählen = laden"); return; }
        g_st_ask_load = 0;
        show_toast(state_load(from) == 0 ? "Gesicherter Zustand geladen" : "Laden fehlgeschlagen: Datei fehlt oder ist beschädigt");
        return;
    }
    default: break;
    }
    if (win < 0) return;
    if (cmd == C_CLOSE) { g_wins[win].open = 0; return; }
    if (win == WIN_FILES) { files_command(cmd); return; }
    if (win == WIN_NOTES) {
        if (cmd >= C_UNDO && cmd <= C_ALL) { static const char keys[6] = { 26, 25, 24, 3, 22, 1 }; notes_key(keys[cmd - C_UNDO]); }
        else if (cmd == C_SAVE) notes_save();
        else if (cmd == C_OPEN) open_folder("/home");
        else if (cmd == C_NEW) {
            char p[40] = "/home/text.txt";
            for (int i = 2; i < 100 && vfs_stat(p, 0, 0) == 0; ++i) ksnprintf(p, sizeof(p), "/home/text%d.txt", i);
            notes_load_file(p);
        }
        return;
    }
    if (win == WIN_TERM) {
        if (cmd == C_COPY) { if (!term_copy_marked()) show_toast("Erst Text mit der Maus markieren"); }
        else if (cmd == C_PASTE) term_paste(term_get_fg_pid() != 0);
        else if (cmd == C_TCLEAR) { g_term_line_count = 1; g_term_lines[0][0] = '\0'; g_term_scroll = 0; }
        return;
    }
    if (win == WIN_SYSMON) {
        if (cmd == C_TKILL) (void)sched_request_exit(g_sel_pid);
        else if (cmd == C_TFORCE) (void)sched_force_kill(g_sel_pid);
        else if (cmd == C_TREFRESH) sched_reap_dead();
        else if (cmd == C_TREAP) sched_reap_dead();
        else if (cmd == C_TCOUNTER) launch_elf_and_report("/bin/counter.elf", "counter.elf");
        else if (cmd == C_THELLO) launch_elf_and_report("/bin/hello.elf", "hello.elf");
        return;
    }
    if (win == WIN_HW) {
        if (cmd == C_PING) { focus_window(WIN_TERM); shell_exec(&g_shell, "ping 10.0.2.2"); }
        else if (cmd == C_SYNC) { focus_window(WIN_TERM); shell_exec(&g_shell, "sync"); }
        else if (cmd == C_CHIME) audio_play_chime();
        return;
    }
    apps_command(win, cmd);
}

void gui_run(const char *cpu_brand, const char *cpu_vendor) {
    fb_get_info(&g_scr_w, &g_scr_h, NULL, NULL);
    g_logo_argb = NULL;
    g_logo_w = 0;
    g_logo_h = 0;
    if (embedded_marinios_logo_size == 0 ||
        png_decode(embedded_marinios_logo, (size_t)embedded_marinios_logo_size,
                   &g_logo_w, &g_logo_h, &g_logo_argb) != 0)
        serial_puts("[GUI ] Failed to load MariniOS logo\n");
    kstrncpy(g_cpu_brand, cpu_brand ? cpu_brand : "", sizeof(g_cpu_brand));
    kstrncpy(g_cpu_vendor, cpu_vendor ? cpu_vendor : "x86-64", sizeof(g_cpu_vendor));

    g_wins[WIN_TERM]    = (GuiWindow){ 116,  44, 620, 448, 1, "Terminal",           0, 0, 0, 0, 0, 0 };
    g_wins[WIN_SYSMON]  = (GuiWindow){ 754,  44, 504, 448, 1, "Task Manager",       0, 0, 0, 0, 0, 0 };
    g_wins[WIN_FILES]   = (GuiWindow){ 170, 220, 560, 420, 0, "File Explorer",      0, 0, 0, 0, 0, 0 };
    g_wins[WIN_NOTES]   = (GuiWindow){ 660, 240, 580, 420, 0, "Text Editor",        0, 0, 0, 0, 0, 0 };
    g_wins[WIN_HW]      = (GuiWindow){ 240, 110, 620, 470, 0, "Display & Hardware", 0, 0, 0, 0, 0, 0 };
    g_wins[WIN_IDE]     = (GuiWindow){ 180,  54, 700, 520, 0, "MariniOS C-IDE",  0, 0, 0, 0, 0, 0 };
    g_wins[WIN_BROWSER] = (GuiWindow){ 200,  70, 720, 520, 0, "Web Browser",        0, 0, 0, 0, 0, 0 };
    g_wins[WIN_GEMINI]  = (GuiWindow){ 220,  86, 680, 500, 0, "Gemini AI",          0, 0, 0, 0, 0, 0 };
    g_wins[WIN_CRASH]   = (GuiWindow){ 260, 120, 630, 420, 0, "Crash Manager",      0, 0, 0, 0, 0, 0 };

    shell_init(&g_shell, term_append_str, shell_open_cb, NULL);
    apps_init(focus_window, apps_term_log_cb);
    uwin_init();
    te_init(&g_notes, NOTES_MAX);
    te_init(&g_dlg_field, 190);
    apps_set_open_dir(open_folder);
    power_set_hook(state_before_off);
    notes_load_file("/home/notes.txt");

    {
        OsConfig cfg;
        cfg_load(&cfg);
        g_theme_id = cfg.theme_id;
        ps2_set_keymap(cfg.keymap_id ? KEYMAP_DE : KEYMAP_US);
        if ((cfg.disp_w != g_scr_w || cfg.disp_h != g_scr_h) && fb_can_resize()) {
            if (fb_set_mode(cfg.disp_w, cfg.disp_h, 1) == 0) {
                fb_get_info(&g_scr_w, &g_scr_h, NULL, NULL);
            }
        }
    }

    state_boot();
    desk_load();
    usbvol_before_eject(state_before_eject);
    (void)diskguard_take_refused();

    term_append_str("MariniOS v1.2 Prism Glass (FAT32 AHCI/NVMe, TLS 1.3, httpd, Python 3 & Audio Studio)\n", NULL);
    term_append_str("Try: 'help', 'fetch', 'hwcheck', 'httpd start 8080', 'studio', 'sh /home/demo.sh', 'selftest'.\n", NULL);

    char ch;
    while (term_out_pop_char(&ch)) term_append_char(ch);

    int32_t mx = 0, my = 0;
    uint8_t prev_btn = 0, btn = 0;
    uint64_t last_refresh_tick = 0;
    uint32_t last_mode_gen = fb_mode_gen();
    int dirty = 1;

    serial_puts("[GUI] Entering desktop compositor loop.\n");

    for (;;) {
        int had_event = 0;

        xhci_poll();
        net_poll();
        {
            char umsg[160];
            if (usbvol_poll(umsg, sizeof(umsg))) {
                serial_printf("[USB ] %s\n", umsg);
                for (int i = 1; i < 4; ++i) { /* a state of the system on the new stick? */
                    int d;
                    if (g_st_place < 0 && place_ready(i) && kstrncmp(umsg, "USB-Stick '", 11) == 0 && fat32v_stat(i, STATE_FILE, &d, 0) == 0)
                        ksnprintf(umsg, sizeof(umsg), "Der Stick unter %s enthält einen gesicherten Zustand: Menü Sichern, laden", usbvol_path(i - 1));
                }
                show_toast(umsg);
                dirty = 1; had_event = 1;
            }
        }

        uint32_t cur_gen = fb_mode_gen();
        if (cur_gen != last_mode_gen) {
            last_mode_gen = cur_gen;
            fb_get_info(&g_scr_w, &g_scr_h, NULL, NULL);
            int32_t max_h = (int32_t)(g_scr_h - DOCK_H - DOCK_MARGIN - 8);
            for (int i = 0; i < WIN_COUNT; ++i) {
                if (g_wins[i].maximized) {
                    g_wins[i].x = 8; g_wins[i].y = TOPBAR_H + 6;
                    g_wins[i].w = (int32_t)g_scr_w - 16;
                    g_wins[i].h = max_h - (TOPBAR_H + 6);
                } else {
                    if (g_wins[i].w > (int32_t)g_scr_w) g_wins[i].w = (int32_t)g_scr_w;
                    if (g_wins[i].h > max_h - TOPBAR_H) g_wins[i].h = max_h - TOPBAR_H;
                    if (g_wins[i].x + g_wins[i].w > (int32_t)g_scr_w) g_wins[i].x = (int32_t)g_scr_w - g_wins[i].w;
                    if (g_wins[i].y + g_wins[i].h > max_h) g_wins[i].y = max_h - g_wins[i].h;
                    if (g_wins[i].x < 0) g_wins[i].x = 0;
                    if (g_wins[i].y < TOPBAR_H + 2) g_wins[i].y = TOPBAR_H + 2;
                }
            }
            for (int s = 0; s < MAX_USER_WINS; ++s) {
                UserWinSlot *uw = uwin_get_slot(s);
                if (uw && uw->active) {
                    int32_t vw = uw->vw, vh = uw->vh;
                    if (vw + 4 > (int32_t)g_scr_w) vw = (int32_t)g_scr_w - 4;
                    if (vh + TITLEBAR_H + 2 > max_h - TOPBAR_H - 2) vh = max_h - TOPBAR_H - TITLEBAR_H - 4;
                    uwin_set_view(s, vw, vh);
                    if (uw->x + uw->vw + 4 > (int32_t)g_scr_w) uw->x = (int32_t)g_scr_w - uw->vw - 4;
                    if (uw->y + uw->vh + TITLEBAR_H + 2 > max_h) uw->y = max_h - uw->vh - TITLEBAR_H - 2;
                    if (uw->x < 0) uw->x = 0;
                    if (uw->y < TOPBAR_H + 2) uw->y = TOPBAR_H + 2;
                }
            }
            desk_area();
            dirty = 1; had_event = 1;
        }

        uwin_reap_closed();
        for (int s = 0; s < MAX_USER_WINS; ++s) {
            UserWinSlot *uw = uwin_get_slot(s);
            if (uw && uw->active) {
                if (g_uwin_known_pid[s] != uw->owner_pid) {
                    g_uwin_known_pid[s] = uw->owner_pid;
                    focus_window(WIN_COUNT + s);
                    state_place_program(s);
                    dirty = 1;
                }
            } else {
                g_uwin_known_pid[s] = 0;
            }
        }
        if (uwin_consume_any_dirty()) { dirty = 1; had_event = 1; }

        while (term_out_pop_char(&ch)) {
            term_append_char(ch);
            dirty = 1; had_event = 1;
        }

        while (ps2_has_key()) {
            char kc = ps2_getchar();
            if (kc) {
                handle_key(kc);
                dirty = 1; had_event = 1;
            }
        }

        int32_t old_mx = mx, old_my = my;
        int mouse_event = ps2_mouse_next_event(&mx, &my, &btn);
        int moved = mx != old_mx || my != old_my;
        (void)ps2_mouse_consume_dirty();
        int32_t wheel = ps2_mouse_consume_wheel();
        if (mouse_event) had_event = 1;
        if (ps2_mouse_take_overflow()) {
            serial_puts("[GUI ] Mouse event queue overflow; input resynchronized\n");
            show_toast("Mausereignisse verloren; bitte erneut klicken");
            dirty = 1;
        }
        int cursor_only = 0;
        if (wheel != 0 || btn != prev_btn) {
            had_event = 1; dirty = 1;
        } else if (moved) {
            had_event = 1;
            int hover_zone = (g_start_menu_open || my < TOPBAR_H ||
                              my >= (int32_t)g_scr_h - DOCK_H - DOCK_MARGIN - 8 ||
                              mx < 90 || (btn & 1) || g_ctx_open);
            int edge_now, mw_now;
            (void)resize_target(mx, my, &edge_now);
            if (g_dlg_open || open_menu(&mw_now)) hover_zone = 1;
            else if (!(btn & 1)) fb_set_cursor(edge_cursor(edge_now));
            if (desk_hover(mx, my)) hover_zone = 1;
            if (hover_zone) dirty = 1;
            else cursor_only = 1;
        }
        if (wheel != 0) {
            for (int zi = TOTAL_WINS - 1; zi >= 0; --zi) {
                int wid = g_zorder[zi];
                if (!win_is_open(wid)) continue;
                int32_t wx, wy, ww, wh;
                win_get_rect(wid, &wx, &wy, &ww, &wh, 0);
                if (point_in_rect(mx, my, wx, wy, ww, wh)) {
                    if (wid == WIN_TERM) {
                        g_term_scroll += (wheel > 0) ? 3 : -3;
                        if (g_term_scroll < 0) g_term_scroll = 0;
                    } else if (wid == WIN_FILES) {
                        g_files_scroll -= (wheel > 0) ? 2 : -2;
                        if (g_files_scroll < 0) g_files_scroll = 0;
                    } else if (wid == WIN_IDE) {
                        apps_wheel_ide(wheel);
                    } else if (wid == WIN_NOTES) {
                        te_scroll(&g_notes, (wheel > 0) ? -3 : 3);
                    } else if (wid >= WIN_COUNT) {
                        uwin_push_wheel(wid - WIN_COUNT, wheel);
                    }
                    break;
                }
            }
        }

        if ((btn & 2) && !(prev_btn & 2)) {
            context_menu_open(mx, my);
            dirty = 1;
        }
        /* Menus, dialog and icons follow the pointer and the release of the button */
        if (moved || btn != prev_btn) {
            int mw;
            MenuBar *mb = open_menu(&mw);
            if (mb) {
                if (mb_move(mb, mx, my, btn & 1)) dirty = 1;
                if ((prev_btn & 1) && !(btn & 1)) {
                    int c = mb_up(mb, mx, my);
                    if (c > 0) menu_command(mw, c);
                }
            }
            if (g_dlg_open && (prev_btn & 1)) icon_dialog_mouse(mx, my, (btn & 1) ? TP_DRAG : TP_UP);
            desk_pointer(mx, my, btn, prev_btn);
        }
        if ((btn & 1) && !(prev_btn & 1)) {
            if (!context_menu_click(mx, my)) handle_mouse_down(mx, my);
            dirty = 1;
        } else if ((btn & 1) && g_resize_win >= 0) {
            if (moved) resize_drag(mx, my);
        } else if ((btn & 1) && g_drag_win >= 0) {
            int32_t dw_w = 0, dw_h = 0;
            int32_t nx = mx - g_drag_off_x;
            int32_t ny = my - g_drag_off_y;
            if (g_drag_win < WIN_COUNT) {
                if (g_wins[g_drag_win].maximized) g_wins[g_drag_win].maximized = 0;
                dw_w = g_wins[g_drag_win].w; dw_h = g_wins[g_drag_win].h;
            } else {
                UserWinSlot *uw = uwin_get_slot(g_drag_win - WIN_COUNT);
                if (uw && uw->active) { uw->maximized = 0; dw_w = uw->vw + 4; dw_h = uw->vh + TITLEBAR_H + 2; }
            }
            if (nx < 0) nx = 0;
            if (ny < TOPBAR_H + 2) ny = TOPBAR_H + 2;
            if (nx + dw_w > (int32_t)g_scr_w) nx = (int32_t)g_scr_w - dw_w;
            int32_t max_b = (int32_t)(g_scr_h - DOCK_H - DOCK_MARGIN - 4);
            if (ny + dw_h > max_b) ny = max_b - dw_h;
            if (g_drag_win < WIN_COUNT) { g_wins[g_drag_win].x = nx; g_wins[g_drag_win].y = ny; }
            else {
                UserWinSlot *uw = uwin_get_slot(g_drag_win - WIN_COUNT);
                if (uw && uw->active) { uw->x = nx; uw->y = ny; }
            }
        } else if (!(btn & 1)) {
            g_drag_win = -1;
            g_resize_win = -1;
        }
        /* While text is marked beyond the edge of a window, keep scrolling without movement */
        static uint64_t last_drag_ms = 0;
        int text_drag = g_press_win >= 0 && g_press_win < WIN_COUNT && (btn & 1) && timer_uptime_ms() - last_drag_ms >= 60;
        if ((moved || btn != prev_btn || text_drag) && g_drag_win < 0 && g_resize_win < 0) {
            if (text_drag) { last_drag_ms = timer_uptime_ms(); dirty = 1; }
            user_window_pointer(mx, my, btn, moved);
        }
        prev_btn = btn;

        uint64_t now = timer_ticks();
        /* Programs report new content through uwin_present(); no need to redraw at 50 Hz */
        if (now - last_refresh_tick >= 25u) {
            dirty = 1;
        }

        if (dirty) {
            last_refresh_tick = now;
            dirty = 0;

            draw_desktop(mx, my);
            int foc = top_window();
            for (int zi = 0; zi < TOTAL_WINS; zi++) {
                int id = g_zorder[zi];
                draw_window(id, id == foc, mx, my);
            }
            draw_topbar_dock_and_launcher(mx, my);
            draw_menu_popups();
            draw_toast();
            draw_icon_dialog(mx, my);
            draw_context_menu(mx, my);
            fb_present_with_cursor(mx, my);
        } else if (cursor_only) {
            fb_present_cursor_move(mx, my);
        }

        if (!(btn & 1) && state_tick()) dirty = 1;
        if (diskguard_take_refused()) {
            show_toast("Nicht gespeichert: Die interne Platte ist schreibgeschützt. Bitte /home oder einen USB-Stick nehmen");
            dirty = 1;
        }

        /* Really give up the CPU: with "hlt" the desktop stayed runnable and, having the
         * higher priority, left programs only about every 16th time slice. */
        if (!had_event)
            sched_sleep_ms(10);
    }
}
