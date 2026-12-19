#include "gui/gui.h"
#include "gui/apps.h"
#include "gui/uwin.h"

#include "cpu/power.h"
#include "cpu/smp.h"
#include "dev/cfg.h"
#include "dev/clip.h"
#include "dev/crash.h"
#include "drivers/ahci.h"
#include "drivers/audio.h"
#include "drivers/fb.h"
#include "drivers/pci.h"
#include "drivers/ps2.h"
#include "drivers/serial.h"
#include "drivers/timer.h"
#include "drivers/xhci.h"
#include "fs/tar.h"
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
#define NOTES_CAP       1536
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
static char g_files_cwd[128] = "/";
static int  g_files_scroll = 0;
static int  g_files_sel = -1;
static char g_files_clip[128] = "";
static char g_files_status[72] = "Klick = Auswaehlen, Doppelklick / Open = Starten";
static int  g_files_edit_mode = 0; /* 0=none, 1=mkdir, 2=rename */
static char g_files_input[32] = "";

/* Notes Editor state */
static char g_notes_path[128] = "/home/notes.txt";
static char g_notes_buf[NOTES_CAP];
static int g_notes_len = 0;
static char g_notes_status[48] = "Ready";

static int point_in_rect(int32_t px, int32_t py, int32_t rx, int32_t ry, int32_t rw, int32_t rh) {
    return px >= rx && px < (rx + rw) && py >= ry && py < (ry + rh);
}

static void term_append_char(char c) {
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
        *w = uw->w + 4; *h = uw->h + TITLEBAR_H + 2;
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

static int top_window(void) {
    for (int i = TOTAL_WINS - 1; i >= 0; i--) {
        int id = g_zorder[i];
        if (win_is_open(id)) return id;
    }
    return -1;
}

static void toggle_maximize(int id) {
    if (id < 0 || id >= WIN_COUNT) return;
    GuiWindow *w = &g_wins[id];
    if (!w->maximized) {
        w->rx = w->x; w->ry = w->y; w->rw = w->w; w->rh = w->h;
        w->x = 8;
        w->y = TOPBAR_H + 6;
        w->w = (int32_t)g_scr_w - 16;
        w->h = (int32_t)g_scr_h - TOPBAR_H - DOCK_H - DOCK_MARGIN - 12;
        w->maximized = 1;
    } else {
        w->x = w->rx; w->y = w->ry; w->w = w->rw; w->h = w->rh;
        w->maximized = 0;
    }
}

static void notes_load_file(const char *path) {
    const void *data = NULL;
    size_t size = 0;
    kstrncpy(g_notes_path, path, sizeof(g_notes_path));
    if (vfs_read_file(path, &data, &size) == 0 && data) {
        size_t copy = (size >= NOTES_CAP) ? (NOTES_CAP - 1) : size;
        kmemcpy(g_notes_buf, data, copy);
        g_notes_buf[copy] = '\0';
        g_notes_len = (int)copy;
        ksnprintf(g_notes_status, sizeof(g_notes_status), "Loaded (%llu B)", (unsigned long long)size);
    } else {
        g_notes_buf[0] = '\0';
        g_notes_len = 0;
        kstrncpy(g_notes_status, "New file", sizeof(g_notes_status));
    }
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
        if (arg && arg[0]) apps_browser_open(arg);
        focus_window(WIN_BROWSER);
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
                if (run_w > 0) { fb_fill_rect((uint32_t)run_x, (uint32_t)dy, run_w, 1u, run_col); run_w = 0; }
                continue;
            }
            int32_t sx = (xx * (int32_t)g_logo_w) / size;
            uint32_t pixel = row[sx];
            uint8_t a = (uint8_t)(pixel >> 24);
            if (a > 16) {
                uint32_t rgb = pixel & 0xFFFFFFu;
                if (run_w > 0 && rgb == run_col) {
                    ++run_w;
                } else {
                    if (run_w > 0) fb_fill_rect((uint32_t)run_x, (uint32_t)dy, run_w, 1u, run_col);
                    run_x = dx;
                    run_w = 1u;
                    run_col = rgb;
                }
            } else if (run_w > 0) {
                fb_fill_rect((uint32_t)run_x, (uint32_t)dy, run_w, 1u, run_col);
                run_w = 0;
            }
        }
        if (run_w > 0) fb_fill_rect((uint32_t)run_x, (uint32_t)dy, run_w, 1u, run_col);
    }
}

static void draw_desktop(int32_t mx, int32_t my) {
    fb_draw_wallpaper(g_theme_id);

    /* MariniOS branding */
    int32_t logo_size = (g_scr_h >= 800) ? 112 : 80;
    int32_t bx = (int32_t)g_scr_w - logo_size - 18;
    int32_t by = TOPBAR_H + 10;
    fb_fill_round_rect_alpha(bx - 8, by - 8, logo_size + 16, logo_size + 48, 12, th_glass_bar(), 150);
    draw_marinios_logo(bx, by, logo_size);
    int32_t label_w = (int32_t)kstrlen("MariniOS Prism") * 8;
    fb_draw_text_scaled((uint32_t)(bx + (logo_size - label_w) / 2), (uint32_t)(by + logo_size + 8),
                        COL_TEXT, 0, 1, 1, "MariniOS Prism");

    /* Clean left-column desktop shortcuts (6 key apps) */
    static const int desk_idx[6] = { 0, 1, 3, 4, 5, 14 };
    for (int i = 0; i < 6; i++) {
        const DockItem *it = &g_dock[desk_idx[i]];
        int32_t ix = 16, iy = TOPBAR_H + 18 + i * 74;
        int hov = point_in_rect(mx, my, ix - 4, iy - 4, 68, 66);
        if (hov) {
            fb_fill_round_rect_alpha(ix - 4, iy - 4, 68, 66, 8, th_accent(), 55);
            fb_draw_round_rect(ix - 4, iy - 4, 68, 66, 8, th_accent());
        }
        draw_app_icon(ix + 16, iy + 2, it->icon, it->accent);
        int32_t lw = (int32_t)kstrlen(it->label) * 8;
        fb_draw_text_scaled((uint32_t)(ix + (60 - lw) / 2), (uint32_t)(iy + 38), COL_TEXT, 0, 1, 1, it->label);
    }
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
    static char vis_buf[64][TERM_LINE_CAP];
    static uint32_t vis_col[64];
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

    int row = 0;
    for (int v = vis_start; v < vis_end && row < hist_rows; ++v, ++row) {
        int slot = v % 64;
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
        case TASK_READY: return "READY";
        case TASK_RUNNING: return "RUN";
        case TASK_SLEEPING: return "SLEEP";
        case TASK_DEAD: return "DEAD";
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

    fb_draw_text_scaled((uint32_t)cx, (uint32_t)cy, COL_WARN, 0, 1, 1, "PID  RING  STATE  MEM(KiB) TICKS   TASK");
    cy += 16;
    fb_fill_rect((uint32_t)cx, (uint32_t)cy, (uint32_t)cw, 1, th_win_border());
    cy += 5;

    Task tasks[32];
    int n = sched_snapshot(tasks, 32);
    int max_show = (w->h - (cy - w->y) - 48) / 18;
    if (max_show < 1) max_show = 1;
    for (int i = 0; i < n && i < max_show; i++) {
        if (tasks[i].pid == g_sel_pid) {
            fb_fill_round_rect(cx, cy - 1, cw, 17, 3, 0x1D3354);
        }
        uint64_t mem_kib = (tasks[i].mem_bytes ? tasks[i].mem_bytes : 16384ULL) / 1024ULL;
        ksnprintf(line, sizeof(line), "%-4u %-5s %-6s %-8llu %-7llu %s",
                  tasks[i].pid,
                  tasks[i].is_user ? "R3" : "R0",
                  state_short(tasks[i].state),
                  (unsigned long long)mem_kib,
                  (unsigned long long)tasks[i].ticks_run,
                  tasks[i].name);
        uint32_t col = (tasks[i].state == TASK_DEAD) ? COL_MUTED
                     : (tasks[i].is_user ? COL_GREEN : COL_TEXT);
        fb_draw_text_scaled((uint32_t)cx, (uint32_t)cy, col, 0, 1, 1, line);
        cy += 18;
    }

    int32_t by = w->y + w->h - 36;
    draw_button(cx,       by, 92,  26, "End Task",
                point_in_rect(mx, my, cx, by, 92, 26) ? COL_RED : 0x7F1D1D, 0xFCA5A5, COL_TEXT);
    draw_button(cx + 100, by, 98,  26, "Clear Dead",
                point_in_rect(mx, my, cx + 100, by, 98, 26) ? COL_BTN_HOVER : COL_BTN_BG, COL_WARN, COL_TEXT);
    draw_button(cx + 206, by, 134, 26, "Run counter.elf",
                point_in_rect(mx, my, cx + 206, by, 134, 26) ? COL_BTN_HOVER : COL_BTN_BG, th_accent(), COL_TEXT);
    draw_button(cx + 348, by, 118, 26, "Run hello.elf",
                point_in_rect(mx, my, cx + 348, by, 118, 26) ? COL_BTN_HOVER : COL_BTN_BG, COL_GREEN, COL_TEXT);
}

static void files_join_path(const char *dir, const char *name, char *out, size_t cap) {
    if (!dir || kstrcmp(dir, "/") == 0) ksnprintf(out, cap, "/%s", name);
    else ksnprintf(out, cap, "%s/%s", dir, name);
}

static void files_commit_edit(void) {
    if (g_files_edit_mode == 0 || g_files_input[0] == '\0') {
        g_files_edit_mode = 0;
        return;
    }
    char dst[128];
    files_join_path(g_files_cwd, g_files_input, dst, sizeof(dst));
    if (g_files_edit_mode == 1) {
        if (vfs_mkdir(dst)) ksnprintf(g_files_status, sizeof(g_files_status), "Ordner erstellt: %s", dst);
        else ksnprintf(g_files_status, sizeof(g_files_status), "Fehler: Ordner existiert/ungueltig");
    } else if (g_files_edit_mode == 2) {
        VfsNode *nodes[24];
        int count = vfs_list(g_files_cwd, nodes, 24);
        if (g_files_sel >= 0 && g_files_sel < count && nodes[g_files_sel]->type == VFS_FILE) {
            char src[128];
            files_join_path(g_files_cwd, nodes[g_files_sel]->name, src, sizeof(src));
            const void *data = 0;
            size_t sz = 0;
            if (vfs_read_file(src, &data, &sz) == 0 && vfs_write_file(dst, data, sz) == 0) {
                if (kstrcmp(src, dst) != 0) (void)vfs_delete(src);
                ksnprintf(g_files_status, sizeof(g_files_status), "Umbenannt: %s", g_files_input);
            } else {
                ksnprintf(g_files_status, sizeof(g_files_status), "Umbenennen fehlgeschlagen");
            }
        }
    }
    g_files_edit_mode = 0;
    g_files_sel = -1;
}

static void files_open_selected(VfsNode *node) {
    if (!node) return;
    char full[128];
    files_join_path(g_files_cwd, node->name, full, sizeof(full));
    if (node->type == VFS_DIR) {
        kstrncpy(g_files_cwd, full, sizeof(g_files_cwd));
        g_files_scroll = 0; g_files_sel = -1;
        g_files_edit_mode = 0;
        return;
    }
    size_t nl = kstrlen(node->name);
    const uint8_t *b = (const uint8_t *)node->data;
    int is_elf = (nl >= 4 && kstrcmp(node->name + nl - 4, ".elf") == 0)
              || (node->size >= 4 && b && b[0] == 0x7F && b[1] == 'E' && b[2] == 'L' && b[3] == 'F');
    if (is_elf) {
        launch_elf_and_report(full, node->name);
    } else if (nl >= 4 && kstrcmp(node->name + nl - 4, ".wav") == 0) {
        const char *argv[2] = { "/bin/player.elf", full };
        (void)elf_exec_args("/bin/player.elf", "player", 2, argv);
    } else if (nl >= 3 && kstrcmp(node->name + nl - 3, ".py") == 0) {
        const char *argv[2] = { "/bin/py.elf", full };
        int pid = elf_exec_args("/bin/py.elf", "py", 2, argv);
        focus_window(WIN_TERM);
        if (pid > 0) term_set_fg_pid((uint32_t)pid);
    } else if (nl >= 3 && kstrcmp(node->name + nl - 3, ".sh") == 0) {
        char sh_cmd[144];
        ksnprintf(sh_cmd, sizeof(sh_cmd), "sh %s", full);
        focus_window(WIN_TERM);
        shell_exec(&g_shell, sh_cmd);
    } else if (nl >= 2 && kstrcmp(node->name + nl - 2, ".c") == 0) {
        apps_ide_load(full);
        focus_window(WIN_IDE);
    } else if (nl >= 5 && kstrcmp(node->name + nl - 5, ".html") == 0) {
        char f_url[144];
        ksnprintf(f_url, sizeof(f_url), "file://%s", full);
        apps_browser_open(f_url);
        focus_window(WIN_BROWSER);
    } else if (nl >= 3 && kstrcmp(node->name + nl - 3, ".md") == 0) {
        const char *argv[2] = { "/bin/writer.elf", full };
        (void)elf_exec_args("/bin/writer.elf", "writer", 2, argv);
    } else if ((nl >= 4 && kstrcmp(node->name + nl - 4, ".bmp") == 0) ||
               (nl >= 4 && kstrcmp(node->name + nl - 4, ".png") == 0) ||
               (nl >= 4 && kstrcmp(node->name + nl - 4, ".ppm") == 0)) {
        const char *argv[2] = { "/bin/viewer.elf", full };
        (void)elf_exec_args("/bin/viewer.elf", "viewer", 2, argv);
    } else {
        notes_load_file(full);
        focus_window(WIN_NOTES);
    }
}

static void draw_files_contents(const GuiWindow *w, int32_t mx, int32_t my) {
    int32_t cx = w->x + 12;
    int32_t cy = w->y + TITLEBAR_H + 8;
    int32_t cw = w->w - 24;

    /* Quick-access roots */
    static const char *roots[5] = { "/", "/home", "/disk", "/ramdisk", "/bin" };
    for (int i = 0; i < 5; ++i) {
        int32_t bx = cx + i * 74;
        int cur = (kstrcmp(g_files_cwd, roots[i]) == 0);
        int hov = point_in_rect(mx, my, bx, cy, 70, 22);
        draw_button(bx, cy, 70, 22, roots[i],
                    cur ? th_title_act() : (hov ? COL_BTN_HOVER : COL_BTN_BG),
                    cur ? th_accent() : th_win_border(), COL_TEXT);
    }
    draw_button(cx + cw - 52, cy, 52, 22, "Up",
                point_in_rect(mx, my, cx + cw - 52, cy, 52, 22) ? COL_BTN_HOVER : COL_BTN_BG, th_accent(), COL_TEXT);
    cy += 28;

    fb_fill_round_rect(cx, cy, cw - 116, 22, 4, 0x09101E);
    fb_draw_round_rect(cx, cy, cw - 116, 22, 4, th_win_border());
    fb_draw_text_scaled((uint32_t)(cx + 8), (uint32_t)(cy + 7), th_accent(), 0, 1, 1, g_files_cwd);
    draw_button(cx + cw - 110, cy, 52, 22, "<", point_in_rect(mx, my, cx + cw - 110, cy, 52, 22) ? COL_BTN_HOVER : COL_BTN_BG, th_win_border(), COL_TEXT);
    draw_button(cx + cw - 52,  cy, 52, 22, ">", point_in_rect(mx, my, cx + cw - 52,  cy, 52, 22) ? COL_BTN_HOVER : COL_BTN_BG, th_win_border(), COL_TEXT);
    cy += 28;

    /* File Explorer 2.0 Action Bar or Inline Input */
    if (g_files_edit_mode == 0) {
        draw_button(cx,       cy, 54, 22, "Open",    point_in_rect(mx, my, cx,       cy, 54, 22) ? COL_BTN_HOVER : COL_BTN_BG, COL_GREEN, COL_TEXT);
        draw_button(cx + 58,  cy, 74, 22, "+Folder", point_in_rect(mx, my, cx + 58,  cy, 74, 22) ? COL_BTN_HOVER : COL_BTN_BG, th_accent(), COL_TEXT);
        draw_button(cx + 136, cy, 66, 22, "Rename",  point_in_rect(mx, my, cx + 136, cy, 66, 22) ? COL_BTN_HOVER : COL_BTN_BG, th_accent(), COL_TEXT);
        draw_button(cx + 206, cy, 54, 22, "Copy",    point_in_rect(mx, my, cx + 206, cy, 54, 22) ? COL_BTN_HOVER : COL_BTN_BG, COL_WARN, COL_TEXT);
        draw_button(cx + 264, cy, 58, 22, "Paste",   point_in_rect(mx, my, cx + 264, cy, 58, 22) ? COL_BTN_HOVER : COL_BTN_BG, COL_WARN, COL_TEXT);
        draw_button(cx + 326, cy, 50, 22, "Del",     point_in_rect(mx, my, cx + 326, cy, 50, 22) ? COL_RED : 0x7F1D1D, 0xFCA5A5, COL_TEXT);
    } else {
        const char *mlbl = (g_files_edit_mode == 1) ? "Ordner:" : "Name:";
        fb_draw_text_scaled((uint32_t)cx, (uint32_t)(cy + 7), COL_WARN, 0, 1, 1, mlbl);
        fb_fill_round_rect(cx + 66, cy, cw - 178, 22, 4, 0x09101E);
        fb_draw_round_rect(cx + 66, cy, cw - 178, 22, 4, th_accent());
        char ibuf[40];
        ksnprintf(ibuf, sizeof(ibuf), "%s_", g_files_input);
        fb_draw_text_scaled((uint32_t)(cx + 72), (uint32_t)(cy + 7), COL_TEXT, 0, 1, 1, ibuf);
        draw_button(cx + cw - 106, cy, 48, 22, "OK",  point_in_rect(mx, my, cx + cw - 106, cy, 48, 22) ? COL_BTN_HOVER : COL_BTN_BG, COL_GREEN, COL_TEXT);
        draw_button(cx + cw - 54,  cy, 54, 22, "Abbr",point_in_rect(mx, my, cx + cw - 54,  cy, 54, 22) ? COL_RED : 0x7F1D1D, 0xFCA5A5, COL_TEXT);
    }
    cy += 28;

    VfsNode *nodes[24];
    int count = vfs_list(g_files_cwd, nodes, 24);
    if (count < 0) {
        fb_draw_text_scaled((uint32_t)cx, (uint32_t)cy, COL_RED, 0, 1, 1, "Directory unreadable");
        return;
    }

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
        char row[96];
        if (nodes[i]->type == VFS_DIR) {
            ksnprintf(row, sizeof(row), "[DIR]  %s/", nodes[i]->name);
            fb_draw_text_scaled((uint32_t)(cx + 8), (uint32_t)(ry + 7), COL_WARN, 0, 1, 1, row);
        } else {
            size_t nl = kstrlen(nodes[i]->name);
            const char *tag = "[TXT]";
            uint32_t col = COL_TEXT;
            if (nl >= 4 && kstrcmp(nodes[i]->name + nl - 4, ".elf") == 0) { tag = "[ELF]"; col = COL_GREEN; }
            else if (nl >= 3 && kstrcmp(nodes[i]->name + nl - 3, ".py") == 0) { tag = "[PY ]"; col = 0x38BDF8; }
            else if (nl >= 3 && kstrcmp(nodes[i]->name + nl - 3, ".sh") == 0) { tag = "[SH ]"; col = 0x4ADE80; }
            else if (nl >= 4 && kstrcmp(nodes[i]->name + nl - 4, ".wav") == 0) { tag = "[WAV]"; col = 0xF472B6; }
            else if (nl >= 2 && kstrcmp(nodes[i]->name + nl - 2, ".c") == 0) { tag = "[C  ]"; col = 0x60A5FA; }
            else if (nl >= 5 && kstrcmp(nodes[i]->name + nl - 5, ".html") == 0) { tag = "[HTM]"; col = 0x2DD4BF; }
            else if ((nl >= 4 && kstrcmp(nodes[i]->name + nl - 4, ".bmp") == 0) ||
                     (nl >= 4 && kstrcmp(nodes[i]->name + nl - 4, ".png") == 0) ||
                     (nl >= 4 && kstrcmp(nodes[i]->name + nl - 4, ".ppm") == 0)) { tag = "[IMG]"; col = 0xFBBF24; }
            ksnprintf(row, sizeof(row), "%s  %-24s %llu B", tag, nodes[i]->name, (unsigned long long)nodes[i]->size);
            fb_draw_text_scaled((uint32_t)(cx + 8), (uint32_t)(ry + 7), col, 0, 1, 1, row);
        }
    }

    fb_draw_text_scaled((uint32_t)cx, (uint32_t)(w->y + w->h - 22), COL_MUTED, 0, 1, 1, g_files_status);
}

static void draw_notes_contents(const GuiWindow *w, int focused, int32_t mx, int32_t my) {
    int32_t cx = w->x + 12;
    int32_t cy = w->y + TITLEBAR_H + 8;
    int32_t cw = w->w - 24;

    fb_draw_text_scaled((uint32_t)cx, (uint32_t)(cy + 6), th_accent(), 0, 1, 1, g_notes_path);
    int hover_copy = point_in_rect(mx, my, w->x + w->w - 228, cy, 52, 24);
    draw_button(w->x + w->w - 228, cy, 52, 24, "Copy",
                hover_copy ? COL_BTN_HOVER : COL_BTN_BG, th_accent(), COL_TEXT);
    int hover_paste = point_in_rect(mx, my, w->x + w->w - 172, cy, 56, 24);
    draw_button(w->x + w->w - 172, cy, 56, 24, "Paste",
                hover_paste ? COL_BTN_HOVER : COL_BTN_BG, COL_WARN, COL_TEXT);
    int hover_save = point_in_rect(mx, my, w->x + w->w - 110, cy, 96, 24);
    draw_button(w->x + w->w - 110, cy, 96, 24, "Save+SATA",
                hover_save ? COL_BTN_HOVER : COL_BTN_BG, COL_GREEN, COL_TEXT);
    cy += 30;

    int32_t bh = w->h - TITLEBAR_H - 72;
    fb_fill_round_rect(cx, cy, cw, bh, 6, 0x09101E);
    fb_draw_round_rect(cx, cy, cw, bh, 6, focused ? th_accent() : th_win_border());

    int cols = (cw - 16) / 8;
    int max_rows = (bh - 14) / 18;
    if (cols > 80) cols = 80;
    char line[84];
    int row = 0, col = 0;
    for (int i = 0; i < g_notes_len && row < max_rows; i++) {
        char c = g_notes_buf[i];
        if (c == '\n' || col >= cols) {
            line[col] = '\0';
            fb_draw_text_scaled((uint32_t)(cx + 8), (uint32_t)(cy + 8 + row * 18), COL_TEXT, 0, 1, 1, line);
            row++; col = 0;
            if (c == '\n') continue;
        }
        line[col++] = c;
    }
    if (row < max_rows) {
        if (focused && ((timer_ticks() / 40) % 2) == 0 && col < cols) line[col++] = '_';
        line[col] = '\0';
        fb_draw_text_scaled((uint32_t)(cx + 8), (uint32_t)(cy + 8 + row * 18), COL_TEXT, 0, 1, 1, line);
    }

    fb_draw_text_scaled((uint32_t)cx, (uint32_t)(w->y + w->h - 24), COL_MUTED, 0, 1, 1, g_notes_status);
}

static void draw_hw_contents(const GuiWindow *w, int32_t mx, int32_t my) {
    int32_t cx = w->x + 14;
    int32_t cy = w->y + TITLEBAR_H + 10;
    int32_t cw = w->w - 28;
    char line[96];

    ksnprintf(line, sizeof(line), "SMP:%u/%u CPU | Disk:%s | USB3:%d | Net:%s | Snd:%s",
              smp_online_count(), smp_cpu_count(),
              ahci_is_ready() ? "AHCI" : "-",
              xhci_hid_device_count(),
              net_is_ready() ? net_driver_name() : "-",
              audio_has_ac97() ? "AC97" : "Spkr");
    fb_draw_text_scaled((uint32_t)cx, (uint32_t)cy, COL_GREEN, 0, 1, 1, line);
    cy += 18;

    if (ahci_is_ready()) {
        ksnprintf(line, sizeof(line), "SATA: %s (%llu MiB) | FAT32 /disk",
                  ahci_model(), (unsigned long long)((ahci_sector_count() * 512ULL) / (1024ULL * 1024ULL)));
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
    int max_rows = (w->h - TITLEBAR_H - 196) / 18;
    for (int i = 0; i < cnt && i < max_rows; i++) {
        const PciDevice *d = pci_get_device(i);
        ksnprintf(line, sizeof(line), "%02x:%02x.%u   %04x:%04x %-8s %s",
                  d->bus, d->slot, d->func, d->vendor_id, d->device_id,
                  pci_vendor_name(d->vendor_id),
                  pci_class_name(d->class_code, d->subclass, d->prog_if));
        fb_draw_text_scaled((uint32_t)cx, (uint32_t)cy, COL_TEXT, 0, 1, 1, line);
        cy += 18;
    }

    /* Theme & Keymap selector row */
    int32_t ty = w->y + w->h - 112;
    fb_draw_text_scaled((uint32_t)cx, (uint32_t)(ty - 14), th_accent(), 0, 1, 1, "Desktop Theme:");
    for (int t = 0; t < 3; ++t) {
        int32_t tx = cx + t * 116;
        int cur = (g_theme_id == t);
        int hov = point_in_rect(mx, my, tx, ty, 108, 22);
        draw_button(tx, ty, 108, 22, g_themes[t].name,
                    cur ? th_title_act() : (hov ? COL_BTN_HOVER : COL_BTN_BG),
                    cur ? g_themes[t].accent : th_win_border(), COL_TEXT);
    }
    fb_draw_text_scaled((uint32_t)(cx + 362), (uint32_t)(ty - 14), th_accent(), 0, 1, 1, "Keyboard Layout:");
    {
        KeymapId km = ps2_get_keymap();
        draw_button(cx + 362, ty, 104, 22, "US QWERTY",
                    (km == KEYMAP_US) ? th_title_act() : (point_in_rect(mx, my, cx + 362, ty, 104, 22) ? COL_BTN_HOVER : COL_BTN_BG),
                    (km == KEYMAP_US) ? th_accent() : th_win_border(), COL_TEXT);
        draw_button(cx + 474, ty, 104, 22, "DE QWERTZ",
                    (km == KEYMAP_DE) ? th_title_act() : (point_in_rect(mx, my, cx + 474, ty, 104, 22) ? COL_BTN_HOVER : COL_BTN_BG),
                    (km == KEYMAP_DE) ? th_accent() : th_win_border(), COL_TEXT);
    }

    /* Resolution selector row */
    static const uint32_t res_w[6] = { 800, 1024, 1280, 1280, 1600, 1920 };
    static const uint32_t res_h[6] = { 600,  768,  720,  800,  900, 1080 };
    static const char *res_lbl[6]  = { "800x600", "1024x768", "1280x720", "1280x800", "1600x900", "1920x1080" };
    int32_t ry = w->y + w->h - 70;
    ksnprintf(line, sizeof(line), "Display (%llux%llu):", (unsigned long long)g_scr_w, (unsigned long long)g_scr_h);
    fb_draw_text_scaled((uint32_t)cx, (uint32_t)(ry - 14), th_accent(), 0, 1, 1, line);
    for (int i = 0; i < 6; ++i) {
        int32_t bx = cx + i * 96;
        int is_cur = ((uint32_t)g_scr_w == res_w[i] && (uint32_t)g_scr_h == res_h[i]);
        int hov = point_in_rect(mx, my, bx, ry, 90, 24);
        draw_button(bx, ry, 90, 24, res_lbl[i],
                    is_cur ? th_title_act() : (hov ? COL_BTN_HOVER : COL_BTN_BG),
                    is_cur ? COL_GREEN : th_win_border(), COL_TEXT);
    }

    int32_t by = w->y + w->h - 36;
    draw_button(cx,       by, 130, 26, "Ping 10.0.2.2",
                point_in_rect(mx, my, cx, by, 130, 26) ? COL_BTN_HOVER : COL_BTN_BG, th_accent(), COL_TEXT);
    draw_button(cx + 142, by, 130, 26, "Sync SATA",
                point_in_rect(mx, my, cx + 142, by, 130, 26) ? COL_BTN_HOVER : COL_BTN_BG, COL_GREEN, COL_TEXT);
    draw_button(cx + 284, by, 120, 26, "Play Chime",
                point_in_rect(mx, my, cx + 284, by, 120, 26) ? COL_BTN_HOVER : COL_BTN_BG, COL_WARN, COL_TEXT);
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
    if (id < WIN_COUNT) {
        int32_t mnx = wx + ww - 72, mxx = wx + ww - 50, clx = wx + ww - 28, cby = wy + 6;
        draw_button(mnx, cby, 18, 18, "_", point_in_rect(mx, my, mnx, cby, 18, 18) ? 0xD97706 : 0x334155, 0xFBBF24, 0xFFFFFF);
        draw_button(mxx, cby, 18, 18, "+", point_in_rect(mx, my, mxx, cby, 18, 18) ? 0x059669 : 0x334155, 0x34D399, 0xFFFFFF);
        draw_button(clx, cby, 20, 18, "x", point_in_rect(mx, my, clx, cby, 20, 18) ? COL_RED : 0x7F1D1D, 0xFCA5A5, 0xFFFFFF);

        /* Bottom-right resize grip */
        if (!g_wins[id].maximized) {
            fb_draw_line(wx + ww - 12, wy + wh - 3, wx + ww - 3, wy + wh - 12, th_win_border());
            fb_draw_line(wx + ww - 7,  wy + wh - 3, wx + ww - 3, wy + wh - 7,  th_accent());
        }
    } else {
        int32_t mnx = wx + ww - 50, clx = wx + ww - 28, cby = wy + 6;
        draw_button(mnx, cby, 18, 18, "_", point_in_rect(mx, my, mnx, cby, 18, 18) ? 0xD97706 : 0x334155, 0xFBBF24, 0xFFFFFF);
        draw_button(clx, cby, 20, 18, "x", point_in_rect(mx, my, clx, cby, 20, 18) ? COL_RED : 0x7F1D1D, 0xFCA5A5, 0xFFFFFF);
    }

    if (id >= WIN_COUNT) {
        UserWinSlot *uw = uwin_get_slot(id - WIN_COUNT);
        if (uw && uw->active && uw->fb_kernel) {
            fb_blit_xrgb(wx + 2, wy + TITLEBAR_H, uw->w, uw->h, uw->fb_kernel);
            uw->dirty = 0;
        }
        return;
    }

    const GuiWindow *w = &g_wins[id];
    fb_set_clip(wx + 2, wy + TITLEBAR_H + 1, ww - 4, wh - TITLEBAR_H - 3);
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

typedef struct {
    const char *title;
    IconKind    icon;
    uint32_t    accent;
} LauncherTile;

static const LauncherTile g_launch_tiles[20] = {
    { "Terminal",     ICO_TERM,    0x38BDF8 },
    { "Python 3",     ICO_PY,      0x38BDF8 },
    { "Media Player", ICO_PLAYER,  0xF472B6 },
    { "Writer",       ICO_WRITER,  0x60A5FA },
    { "HTML Studio",  ICO_HTML,    0x38BDF8 },
    { "Paint Studio", ICO_PAINT,   0xF472B6 },
    { "Image Viewer", ICO_VIEWER,  0x2DD4BF },
    { "Calculator",   ICO_CALC,    0x34D399 },
    { "C-IDE",        ICO_IDE,     0x60A5FA },
    { "Web Browser",  ICO_BROWSER, 0x2DD4BF },
    { "Gemini AI",    ICO_GEMINI,  0xC084FC },
    { "Text Editor",  ICO_NOTES,   0xA78BFA },
    { "Files",        ICO_FILES,   0xFBBF24 },
    { "Task Manager", ICO_SYSMON,  0x34D399 },
    { "Display & HW", ICO_HW,      0x60A5FA },
    { "Crash Mgr",    ICO_CRASH,   0xEF4444 },
    { "Prism 3D",     ICO_RAY3D,   0xFBBF24 },
    { "Snake",        ICO_GAMES,   0x4ADE80 },
    { "Tetris",       ICO_GAMES,   0x38BDF8 },
    { "Pong",         ICO_GAMES,   0xF472B6 }
};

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
    if (foc >= 0) {
        const char *ft = 0;
        int32_t rx, ry, rw, rh;
        win_get_rect(foc, &rx, &ry, &rw, &rh, &ft);
        if (ft) {
            char short_ft[19];
            kstrncpy(short_ft, ft, sizeof(short_ft));
            fb_draw_text_scaled(130, 10, COL_TEXT, 0, 1, 1, short_ft);
        }
    }

    /* Running/minimized Ring-3 or extra pills in topbar center */
    int32_t px = 286;
    int32_t max_px = (int32_t)g_scr_w - 470;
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

    char res_s[24], clk_s[32], ram_s[32];
    ksnprintf(res_s, sizeof(res_s), "%llux%llu", (unsigned long long)g_scr_w, (unsigned long long)g_scr_h);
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

    rx -= 88;
    draw_button(rx, 3, 80, 22, res_s,
                point_in_rect(mx, my, rx, 3, 80, 22) ? COL_BTN_HOVER : 0x162238, th_win_border(), th_accent());

    rx -= 76;
    draw_button(rx, 3, 70, 22, g_themes[g_theme_id].name,
                point_in_rect(mx, my, rx, 3, 70, 22) ? COL_BTN_HOVER : 0x162238, th_accent(), COL_TEXT);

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

    /* 3. Grid App Launcher Overlay (4x5 = 20 Apps & Games) */
    if (g_start_menu_open) {
        int32_t lw = 568, lh = 356;
        int32_t lx = 10, ly = TOPBAR_H + 8;
        fb_fill_round_rect_alpha(lx + 6, ly + 7, lw, lh, 12, 0x02050E, 130);
        fb_fill_round_rect_alpha(lx, ly, lw, lh, 12, th_glass_bar(), 240);
        fb_draw_round_rect(lx, ly, lw, lh, 12, th_accent());

        fb_draw_text_scaled((uint32_t)(lx + 16), (uint32_t)(ly + 14), th_accent(), 0, 1, 1,
                            "MariniOS Prism Launcher (Apps, Tools & 3D/Retro Games)");
        fb_fill_rect((uint32_t)(lx + 14), (uint32_t)(ly + 30), (uint32_t)(lw - 28), 1, th_win_border());

        for (int i = 0; i < 20; ++i) {
            int col = i % 4, row = i / 4;
            int32_t tx = lx + 14 + col * 136;
            int32_t ty = ly + 40 + row * 52;
            int hov = point_in_rect(mx, my, tx, ty, 128, 46);
            fb_fill_round_rect_alpha(tx, ty, 128, 46, 8, hov ? COL_BTN_HOVER : 0x162238, hov ? 220 : 180);
            fb_draw_round_rect(tx, ty, 128, 46, 8, hov ? g_launch_tiles[i].accent : th_win_border());
            draw_app_icon(tx + 8, ty + 9, g_launch_tiles[i].icon, g_launch_tiles[i].accent);
            fb_draw_text_scaled((uint32_t)(tx + 42), (uint32_t)(ty + 19), COL_TEXT, 0, 1, 1, g_launch_tiles[i].title);
        }

        int32_t pby = ly + lh - 38;
        draw_button(lx + 14,  pby, 112, 26, "Switch Theme",
                    point_in_rect(mx, my, lx + 14,  pby, 112, 26) ? COL_BTN_HOVER : COL_BTN_BG, th_accent(), COL_TEXT);
        draw_button(lx + 132, pby, 102, 26, "Audio Studio",
                    point_in_rect(mx, my, lx + 132, pby, 102, 26) ? COL_BTN_HOVER : COL_BTN_BG, 0xA78BFA, COL_TEXT);
        draw_button(lx + 240, pby, 84,  26, "Breakout",
                    point_in_rect(mx, my, lx + 240, pby, 84,  26) ? COL_BTN_HOVER : COL_BTN_BG, 0xFBBF24, COL_TEXT);
        draw_button(lx + 330, pby, 106, 26, "Reboot",
                    point_in_rect(mx, my, lx + 330, pby, 106, 26) ? COL_RED : 0x7F1D1D, 0xFCA5A5, COL_TEXT);
        draw_button(lx + 442, pby, 112, 26, "Power Off",
                    point_in_rect(mx, my, lx + 442, pby, 112, 26) ? COL_RED : 0x7F1D1D, 0xFCA5A5, COL_TEXT);
    }
}

static void launch_launcher_tile(int i) {
    if (i == 0) focus_window(WIN_TERM);
    else if (i == 1) { focus_window(WIN_TERM); shell_exec(&g_shell, "py"); }
    else if (i == 2) (void)elf_exec("/bin/player.elf", "player");
    else if (i == 3) (void)elf_exec("/bin/writer.elf", "writer");
    else if (i == 4) (void)elf_exec("/bin/htmled.elf", "htmled");
    else if (i == 5) (void)elf_exec("/bin/paint.elf", "paint");
    else if (i == 6) (void)elf_exec("/bin/viewer.elf", "viewer");
    else if (i == 7) (void)elf_exec("/bin/calc.elf", "calc");
    else if (i == 8) focus_window(WIN_IDE);
    else if (i == 9) focus_window(WIN_BROWSER);
    else if (i == 10) focus_window(WIN_GEMINI);
    else if (i == 11) { if (g_notes_len == 0) notes_load_file("/home/notes.txt"); focus_window(WIN_NOTES); }
    else if (i == 12) focus_window(WIN_FILES);
    else if (i == 13) focus_window(WIN_SYSMON);
    else if (i == 14) focus_window(WIN_HW);
    else if (i == 15) focus_window(WIN_CRASH);
    else if (i == 16) (void)elf_exec("/bin/ray3d.elf", "ray3d");
    else if (i == 17) (void)elf_exec("/bin/snake.elf", "snake");
    else if (i == 18) (void)elf_exec("/bin/tetris.elf", "tetris");
    else if (i == 19) (void)elf_exec("/bin/pong.elf", "pong");
}

static void handle_files_click(const GuiWindow *w, int32_t mx, int32_t my) {
    int32_t cx = w->x + 12;
    int32_t cy = w->y + TITLEBAR_H + 8;
    int32_t cw = w->w - 24;

    static const char *roots[5] = { "/", "/home", "/disk", "/ramdisk", "/bin" };
    for (int i = 0; i < 5; ++i) {
        if (point_in_rect(mx, my, cx + i * 74, cy, 70, 22)) {
            kstrncpy(g_files_cwd, roots[i], sizeof(g_files_cwd));
            g_files_scroll = 0; g_files_sel = -1; g_files_edit_mode = 0;
            return;
        }
    }
    if (point_in_rect(mx, my, cx + cw - 52, cy, 52, 22)) {
        if (kstrcmp(g_files_cwd, "/") != 0) {
            size_t len = kstrlen(g_files_cwd);
            while (len > 1 && g_files_cwd[len - 1] != '/') len--;
            if (len > 1) len--;
            g_files_cwd[len] = '\0';
            if (g_files_cwd[0] == '\0') kstrncpy(g_files_cwd, "/", sizeof(g_files_cwd));
        }
        g_files_scroll = 0; g_files_sel = -1; g_files_edit_mode = 0;
        return;
    }
    cy += 28;

    if (point_in_rect(mx, my, cx + cw - 110, cy, 52, 22)) {
        if (g_files_scroll > 0) g_files_scroll -= 6;
        if (g_files_scroll < 0) g_files_scroll = 0;
        return;
    }
    if (point_in_rect(mx, my, cx + cw - 52, cy, 52, 22)) {
        g_files_scroll += 6;
        return;
    }
    cy += 28;

    VfsNode *nodes[24];
    int count = vfs_list(g_files_cwd, nodes, 24);

    /* File Explorer 2.0 Action Bar or Inline Input */
    if (g_files_edit_mode == 0) {
        if (point_in_rect(mx, my, cx, cy, 54, 22)) {
            if (g_files_sel >= 0 && g_files_sel < count)
                files_open_selected(nodes[g_files_sel]);
            return;
        }
        if (point_in_rect(mx, my, cx + 58, cy, 74, 22)) {
            g_files_edit_mode = 1;
            kstrncpy(g_files_input, "neu", sizeof(g_files_input));
            ksnprintf(g_files_status, sizeof(g_files_status), "Ordnernamen tippen + Enter/OK");
            return;
        }
        if (point_in_rect(mx, my, cx + 136, cy, 66, 22)) {
            if (g_files_sel >= 0 && g_files_sel < count && nodes[g_files_sel]->type == VFS_FILE) {
                g_files_edit_mode = 2;
                kstrncpy(g_files_input, nodes[g_files_sel]->name, sizeof(g_files_input));
                ksnprintf(g_files_status, sizeof(g_files_status), "Neuen Namen tippen + Enter/OK");
            } else {
                ksnprintf(g_files_status, sizeof(g_files_status), "Bitte zuerst eine Datei auswaehlen");
            }
            return;
        }
        if (point_in_rect(mx, my, cx + 206, cy, 54, 22)) {
            if (g_files_sel >= 0 && g_files_sel < count && nodes[g_files_sel]->type == VFS_FILE) {
                files_join_path(g_files_cwd, nodes[g_files_sel]->name, g_files_clip, sizeof(g_files_clip));
                ksnprintf(g_files_status, sizeof(g_files_status), "Kopiert: %s", g_files_clip);
            }
            return;
        }
        if (point_in_rect(mx, my, cx + 264, cy, 58, 22)) {
            if (g_files_clip[0]) {
                const char *bn = g_files_clip;
                for (const char *p = g_files_clip; *p; ++p) if (*p == '/') bn = p + 1;
                char dst[128];
                files_join_path(g_files_cwd, bn, dst, sizeof(dst));
                if (kstrcmp(dst, g_files_clip) == 0) {
                    char alt[40];
                    ksnprintf(alt, sizeof(alt), "cp_%s", bn);
                    files_join_path(g_files_cwd, alt, dst, sizeof(dst));
                }
                const void *data = 0;
                size_t sz = 0;
                if (vfs_read_file(g_files_clip, &data, &sz) == 0 && vfs_write_file(dst, data, sz) == 0) {
                    ksnprintf(g_files_status, sizeof(g_files_status), "Eingefuegt: %s", dst);
                } else {
                    ksnprintf(g_files_status, sizeof(g_files_status), "Paste fehlgeschlagen");
                }
            }
            return;
        }
        if (point_in_rect(mx, my, cx + 326, cy, 50, 22)) {
            if (g_files_sel >= 0 && g_files_sel < count) {
                char target[128];
                files_join_path(g_files_cwd, nodes[g_files_sel]->name, target, sizeof(target));
                if (vfs_delete(target) == 0) {
                    ksnprintf(g_files_status, sizeof(g_files_status), "Geloescht: %s", target);
                    g_files_sel = -1;
                } else {
                    ksnprintf(g_files_status, sizeof(g_files_status), "Loeschen fehlgeschlagen");
                }
            }
            return;
        }
    } else {
        if (point_in_rect(mx, my, cx + cw - 106, cy, 48, 22)) {
            files_commit_edit();
            return;
        }
        if (point_in_rect(mx, my, cx + cw - 54, cy, 54, 22)) {
            g_files_edit_mode = 0;
            ksnprintf(g_files_status, sizeof(g_files_status), "Abgebrochen");
            return;
        }
        return;
    }
    cy += 28;

    int max_rows = (w->h - (cy - w->y) - 34) / 24;
    for (int r = 0; r < max_rows && (g_files_scroll + r) < count; r++) {
        int i = g_files_scroll + r;
        int32_t ry = cy + r * 24;
        if (point_in_rect(mx, my, cx, ry, cw, 22)) {
            if (g_files_sel == i) {
                files_open_selected(nodes[i]);
            } else {
                g_files_sel = i;
                ksnprintf(g_files_status, sizeof(g_files_status), "Ausgewaehlt: %s (nochmal klicken/Open)", nodes[i]->name);
            }
            return;
        }
    }
}

static void handle_mouse_down(int32_t mx, int32_t my) {
    /* 1. Launcher Overlay if open */
    if (g_start_menu_open) {
        int32_t lw = 568, lh = 356;
        int32_t lx = 10, ly = TOPBAR_H + 8;
        if (point_in_rect(mx, my, lx, ly, lw, lh)) {
            for (int i = 0; i < 20; ++i) {
                int col = i % 4, row = i / 4;
                int32_t tx = lx + 14 + col * 136;
                int32_t ty = ly + 40 + row * 52;
                if (point_in_rect(mx, my, tx, ty, 128, 46)) {
                    g_start_menu_open = 0;
                    launch_launcher_tile(i);
                    return;
                }
            }
            int32_t pby = ly + lh - 38;
            if (point_in_rect(mx, my, lx + 14, pby, 112, 26)) {
                g_theme_id = (g_theme_id + 1) % 3;
                save_os_cfg();
                return;
            }
            if (point_in_rect(mx, my, lx + 132, pby, 102, 26)) {
                g_start_menu_open = 0;
                (void)elf_exec("/bin/studio.elf", "studio");
                return;
            }
            if (point_in_rect(mx, my, lx + 240, pby, 84, 26)) {
                g_start_menu_open = 0;
                (void)elf_exec("/bin/breakout.elf", "breakout");
                return;
            }
            if (point_in_rect(mx, my, lx + 330, pby, 106, 26)) sys_reboot();
            if (point_in_rect(mx, my, lx + 442, pby, 112, 26)) sys_shutdown();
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
        int32_t px = 250;
        int32_t max_px = (int32_t)g_scr_w - 470;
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
        int32_t res_x = rx - 88;
        int32_t thm_x = res_x - 76;
        int32_t kb_x  = thm_x - 40;
        if (point_in_rect(mx, my, res_x, 3, 80, 22)) { focus_window(WIN_HW); return; }
        if (point_in_rect(mx, my, thm_x, 3, 70, 22)) { g_theme_id = (g_theme_id + 1) % 3; save_os_cfg(); return; }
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
                if (act < WIN_COUNT) {
                    if (act == WIN_NOTES && g_notes_len == 0) notes_load_file("/home/notes.txt");
                    if (g_wins[act].open && !g_wins[act].minimized && top_window() == act) {
                        g_wins[act].minimized = 1;
                    } else {
                        focus_window(act);
                    }
                } else if (act == 10) { focus_window(WIN_TERM); shell_exec(&g_shell, "py"); }
                else if (act == 11) (void)elf_exec("/bin/player.elf", "player");
                else if (act == 12) (void)elf_exec("/bin/snake.elf", "snake");
                else if (act == 13) (void)elf_exec("/bin/writer.elf", "writer");
                else if (act == 14) (void)elf_exec("/bin/htmled.elf", "htmled");
                else if (act == 15) (void)elf_exec("/bin/calc.elf", "calc");
                else if (act == 16) (void)elf_exec("/bin/paint.elf", "paint");
                else if (act == 17) (void)elf_exec("/bin/viewer.elf", "viewer");
                else if (act == 18) (void)elf_exec("/bin/ray3d.elf", "ray3d");
                else if (act == 19) (void)elf_exec("/bin/studio.elf", "studio");
                return;
            }
        }
        return;
    }

    /* 4. Windows top-to-bottom */
    for (int zi = TOTAL_WINS - 1; zi >= 0; zi--) {
        int id = g_zorder[zi];
        if (!win_is_open(id)) continue;
        int32_t wx, wy, ww, wh;
        win_get_rect(id, &wx, &wy, &ww, &wh, 0);
        if (point_in_rect(mx, my, wx, wy, ww, wh)) {
            focus_window(id);

            if (id < WIN_COUNT) {
                int32_t mnx = wx + ww - 72, mxx = wx + ww - 50, clx = wx + ww - 28, cby = wy + 6;
                if (point_in_rect(mx, my, clx, cby, 20, 18)) { g_wins[id].open = 0; return; }
                if (point_in_rect(mx, my, mnx, cby, 18, 18)) { g_wins[id].minimized = 1; return; }
                if (point_in_rect(mx, my, mxx, cby, 18, 18)) { toggle_maximize(id); return; }

                if (!g_wins[id].maximized && point_in_rect(mx, my, wx + ww - 14, wy + wh - 14, 14, 14)) {
                    g_resize_win = id;
                    g_drag_off_x = wx + ww - mx;
                    g_drag_off_y = wy + wh - my;
                    return;
                }
            } else {
                int32_t mnx = wx + ww - 50, clx = wx + ww - 28, cby = wy + 6;
                if (point_in_rect(mx, my, mnx, cby, 18, 18)) {
                    UserWinSlot *uw = uwin_get_slot(id - WIN_COUNT);
                    if (uw && uw->active) uw->minimized = 1;
                    return;
                }
                if (point_in_rect(mx, my, clx, cby, 20, 18)) {
                    UserWinSlot *uw = uwin_get_slot(id - WIN_COUNT);
                    if (uw && uw->active) {
                        uint32_t pid = uw->owner_pid;
                        uwin_close(id - WIN_COUNT, pid);
                        sched_kill(pid);
                    }
                    return;
                }
            }

            if (point_in_rect(mx, my, wx, wy, ww, TITLEBAR_H)) {
                g_drag_win = id;
                g_drag_off_x = mx - wx;
                g_drag_off_y = my - wy;
                return;
            }
            if (id >= WIN_COUNT) {
                uwin_push_mouse(id - WIN_COUNT, mx - (wx + 2), my - (wy + TITLEBAR_H), 1);
                return;
            }

            GuiWindow *w = &g_wins[id];
            if (id == WIN_SYSMON) {
                int32_t cx = w->x + 14;
                int32_t list_y = w->y + TITLEBAR_H + 10 + 18 + 24 + 16 + 20 + 16 + 22 + 21;
                Task tasks[32];
                int n = sched_snapshot(tasks, 32);
                for (int i = 0; i < n && i < 10; i++) {
                    if (point_in_rect(mx, my, cx, list_y + i * 18, w->w - 28, 17)) {
                        g_sel_pid = tasks[i].pid;
                        return;
                    }
                }
                int32_t by = w->y + w->h - 36;
                if (point_in_rect(mx, my, cx, by, 92, 26)) (void)sched_kill(g_sel_pid);
                else if (point_in_rect(mx, my, cx + 100, by, 98, 26)) sched_reap_dead();
                else if (point_in_rect(mx, my, cx + 206, by, 134, 26)) launch_elf_and_report("/bin/counter.elf", "counter.elf");
                else if (point_in_rect(mx, my, cx + 348, by, 118, 26)) launch_elf_and_report("/bin/hello.elf", "hello.elf");
            } else if (id == WIN_FILES) {
                handle_files_click(w, mx, my);
            } else if (id == WIN_NOTES) {
                int32_t sy = w->y + TITLEBAR_H + 8;
                if (point_in_rect(mx, my, w->x + w->w - 228, sy, 52, 24)) {
                    int n = clip_set(g_notes_buf, (size_t)g_notes_len);
                    ksnprintf(g_notes_status, sizeof(g_notes_status), "Copied %d B", n);
                } else if (point_in_rect(mx, my, w->x + w->w - 172, sy, 56, 24)) {
                    char cbuf[512];
                    int n = clip_get(cbuf, sizeof(cbuf));
                    int add = 0;
                    for (int k = 0; k < n && g_notes_len + 1 < NOTES_CAP; ++k) {
                        g_notes_buf[g_notes_len++] = cbuf[k];
                        add++;
                    }
                    g_notes_buf[g_notes_len] = '\0';
                    ksnprintf(g_notes_status, sizeof(g_notes_status), "Pasted %d B*", add);
                } else if (point_in_rect(mx, my, w->x + w->w - 110, sy, 96, 24)) {
                    if (vfs_write_file(g_notes_path, g_notes_buf, (size_t)g_notes_len) == 0) {
                        if (ahci_is_ready() && ahci_vfs_sync() == 0)
                            ksnprintf(g_notes_status, sizeof(g_notes_status), "Saved VFS + SATA (%d B)", g_notes_len);
                        else
                            ksnprintf(g_notes_status, sizeof(g_notes_status), "Saved VFS (%d B)", g_notes_len);
                    } else {
                        kstrncpy(g_notes_status, "Save failed", sizeof(g_notes_status));
                    }
                }
            } else if (id == WIN_HW) {
                int32_t cx = w->x + 14;
                int32_t ty = w->y + w->h - 112;
                for (int t = 0; t < 3; ++t) {
                    if (point_in_rect(mx, my, cx + t * 116, ty, 108, 22)) {
                        g_theme_id = t;
                        save_os_cfg();
                        return;
                    }
                }
                if (point_in_rect(mx, my, cx + 362, ty, 104, 22)) { ps2_set_keymap(KEYMAP_US); save_os_cfg(); return; }
                if (point_in_rect(mx, my, cx + 474, ty, 104, 22)) { ps2_set_keymap(KEYMAP_DE); save_os_cfg(); return; }
                int32_t ry = w->y + w->h - 70;
                static const uint32_t res_w[6] = { 800, 1024, 1280, 1280, 1600, 1920 };
                static const uint32_t res_h[6] = { 600,  768,  720,  800,  900, 1080 };
                for (int i = 0; i < 6; ++i) {
                    if (point_in_rect(mx, my, cx + i * 96, ry, 90, 24)) {
                        if (fb_set_mode(res_w[i], res_h[i], 1) == 0) {
                            g_scr_w = res_w[i]; g_scr_h = res_h[i];
                            save_os_cfg();
                        } else {
                            focus_window(WIN_TERM);
                            term_append_str("[DISP] Live resize requires Bochs/QEMU VBE (use limine.conf on UEFI)\n", NULL);
                        }
                        return;
                    }
                }
                int32_t by = w->y + w->h - 36;
                if (point_in_rect(mx, my, cx, by, 130, 26)) { focus_window(WIN_TERM); shell_exec(&g_shell, "ping 10.0.2.2"); }
                else if (point_in_rect(mx, my, cx + 142, by, 130, 26)) { focus_window(WIN_TERM); shell_exec(&g_shell, "sync"); }
                else if (point_in_rect(mx, my, cx + 284, by, 120, 26)) audio_play_chime();
            } else if (id == WIN_IDE) {
                apps_click_ide(w->x, w->y, w->w, w->h, mx, my);
            } else if (id == WIN_BROWSER) {
                apps_click_browser(w->x, w->y, w->w, w->h, mx, my);
            } else if (id == WIN_GEMINI) {
                apps_click_gemini(w->x, w->y, w->w, w->h, mx, my);
            } else if (id == WIN_CRASH) {
                apps_click_crash(w->x, w->y, w->w, w->h, mx, my);
            }
            return;
        }
    }

    /* 5. Left-column Desktop Icons */
    static const int desk_idx[6] = { 0, 1, 3, 4, 5, 14 };
    for (int i = 0; i < 6; i++) {
        int32_t ix = 16, iy = TOPBAR_H + 18 + i * 74;
        if (point_in_rect(mx, my, ix - 4, iy - 4, 68, 66)) {
            int act = g_dock[desk_idx[i]].action;
            if (act < WIN_COUNT) {
                if (act == WIN_NOTES && g_notes_len == 0) notes_load_file("/home/notes.txt");
                focus_window(act);
            } else if (act == 10) { focus_window(WIN_TERM); shell_exec(&g_shell, "py"); }
            else if (act == 11) (void)elf_exec("/bin/player.elf", "player");
            else if (act == 12) (void)elf_exec("/bin/snake.elf", "snake");
            else if (act == 13) (void)elf_exec("/bin/writer.elf", "writer");
            else if (act == 14) (void)elf_exec("/bin/htmled.elf", "htmled");
            else if (act == 15) (void)elf_exec("/bin/calc.elf", "calc");
            else if (act == 16) (void)elf_exec("/bin/paint.elf", "paint");
            else if (act == 17) (void)elf_exec("/bin/viewer.elf", "viewer");
            else if (act == 18) (void)elf_exec("/bin/ray3d.elf", "ray3d");
            else if (act == 19) (void)elf_exec("/bin/studio.elf", "studio");
            return;
        }
    }
}

static void handle_key(char c) {
    int foc = top_window();
    if (foc >= WIN_COUNT) {
        uwin_push_key(foc - WIN_COUNT, (uint32_t)(uint8_t)c);
        return;
    }
    if (foc == WIN_IDE) { apps_key_ide(c); return; }
    if (foc == WIN_BROWSER) { apps_key_browser(c); return; }
    if (foc == WIN_GEMINI) { apps_key_gemini(c); return; }
    if (foc == WIN_FILES && g_files_edit_mode != 0) {
        size_t len = kstrlen(g_files_input);
        if (c == '\n') {
            files_commit_edit();
        } else if (c == 27) {
            g_files_edit_mode = 0;
            ksnprintf(g_files_status, sizeof(g_files_status), "Abgebrochen");
        } else if (c == '\b' || c == 127) {
            if (len > 0) g_files_input[len - 1] = '\0';
        } else if (c >= 33 && c < 127 && c != '/' && len + 1 < sizeof(g_files_input)) {
            g_files_input[len] = c;
            g_files_input[len + 1] = '\0';
        }
        return;
    }
    if (foc == WIN_NOTES) {
        if (c == 3 || c == 24) { /* Ctrl+C / Ctrl+X */
            int n = clip_set(g_notes_buf, (size_t)g_notes_len);
            if (c == 24) { g_notes_len = 0; g_notes_buf[0] = '\0'; }
            ksnprintf(g_notes_status, sizeof(g_notes_status), c == 24 ? "Cut %d B*" : "Copied %d B", n);
        } else if (c == 22) { /* Ctrl+V */
            char cbuf[512];
            int n = clip_get(cbuf, sizeof(cbuf));
            int add = 0;
            for (int k = 0; k < n && g_notes_len + 1 < NOTES_CAP; ++k) {
                g_notes_buf[g_notes_len++] = cbuf[k];
                add++;
            }
            g_notes_buf[g_notes_len] = '\0';
            ksnprintf(g_notes_status, sizeof(g_notes_status), "Pasted %d B*", add);
        } else if (c == '\b' || c == 127) {
            if (g_notes_len > 0) {
                g_notes_len--;
                g_notes_buf[g_notes_len] = '\0';
                kstrncpy(g_notes_status, "Modified*", sizeof(g_notes_status));
            }
        } else if (c == '\n' || (c >= 32 && c < 127)) {
            if (g_notes_len + 1 < NOTES_CAP) {
                g_notes_buf[g_notes_len++] = c;
                g_notes_buf[g_notes_len] = '\0';
                kstrncpy(g_notes_status, "Modified*", sizeof(g_notes_status));
            }
        }
        return;
    }

    if (!win_is_open(WIN_TERM)) focus_window(WIN_TERM);

    uint32_t fg = term_get_fg_pid();
    if (fg != 0) {
        if (c == 3) {
            term_append_str("^C\n", NULL);
            g_term_input_len = 0; g_term_input[0] = '\0';
            sched_kill(fg); term_set_fg_pid(0);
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
    } else if (c == 22) {
        char cbuf[INPUT_CAP];
        int n = clip_get(cbuf, sizeof(cbuf));
        for (int k = 0; k < n && g_term_input_len + 1 < INPUT_CAP; ++k) {
            if (cbuf[k] == '\n' || cbuf[k] == '\r') break;
            if (cbuf[k] >= 32 && cbuf[k] < 127) {
                g_term_input[g_term_input_len++] = cbuf[k];
            }
        }
        g_term_input[g_term_input_len] = '\0';
    } else if (c == '\b' || c == 127) {
        if (g_term_input_len > 0) { g_term_input_len--; g_term_input[g_term_input_len] = '\0'; }
    } else if (c >= 32 && c < 127) {
        if (g_term_input_len + 1 < INPUT_CAP) { g_term_input[g_term_input_len++] = c; g_term_input[g_term_input_len] = '\0'; }
    }
}

void gui_run(const char *cpu_brand, const char *cpu_vendor) {
    fb_get_info(&g_scr_w, &g_scr_h, NULL, NULL);
    g_logo_argb = NULL;
    g_logo_w = 0;
    g_logo_h = 0;
    if (embedded_marinios_logo_size > 0) {
        png_decode(embedded_marinios_logo, (size_t)embedded_marinios_logo_size,
                    &g_logo_w, &g_logo_h, &g_logo_argb);
    }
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

    term_append_str("MariniOS v1.0 Prism Glass (FAT32 AHCI/NVMe, TLS 1.2, httpd, Python 3 & Audio Studio)\n", NULL);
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
                    if (uw->x + uw->w + 4 > (int32_t)g_scr_w) uw->x = (int32_t)g_scr_w - uw->w - 4;
                    if (uw->y + uw->h + TITLEBAR_H + 2 > max_h) uw->y = max_h - uw->h - TITLEBAR_H - 2;
                    if (uw->x < 0) uw->x = 0;
                    if (uw->y < TOPBAR_H + 2) uw->y = TOPBAR_H + 2;
                }
            }
            dirty = 1; had_event = 1;
        }

        uwin_reap_closed();
        for (int s = 0; s < MAX_USER_WINS; ++s) {
            UserWinSlot *uw = uwin_get_slot(s);
            if (uw && uw->active) {
                if (g_uwin_known_pid[s] != uw->owner_pid) {
                    g_uwin_known_pid[s] = uw->owner_pid;
                    focus_window(WIN_COUNT + s);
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

        int moved = ps2_mouse_consume_dirty();
        int32_t wheel = ps2_mouse_consume_wheel();
        ps2_mouse_get_state(&mx, &my, &btn);
        int cursor_only = 0;
        if (wheel != 0 || btn != prev_btn) {
            had_event = 1; dirty = 1;
        } else if (moved) {
            had_event = 1;
            int hover_zone = (g_start_menu_open || my < TOPBAR_H ||
                              my >= (int32_t)g_scr_h - DOCK_H - DOCK_MARGIN - 8 ||
                              mx < 90 || (btn & 1));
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
                    } else if (wid >= WIN_COUNT) {
                        uwin_push_wheel(wid - WIN_COUNT, wheel);
                    }
                    break;
                }
            }
        }

        if ((btn & 1) && !(prev_btn & 1)) {
            handle_mouse_down(mx, my);
            dirty = 1;
        } else if ((btn & 1) && g_resize_win >= 0 && g_resize_win < WIN_COUNT) {
            GuiWindow *rw = &g_wins[g_resize_win];
            int32_t nw = (mx + g_drag_off_x) - rw->x;
            int32_t nh = (my + g_drag_off_y) - rw->y;
            if (nw < 360) nw = 360;
            if (nh < 240) nh = 240;
            if (rw->x + nw > (int32_t)g_scr_w) nw = (int32_t)g_scr_w - rw->x;
            int32_t max_b = (int32_t)(g_scr_h - DOCK_H - DOCK_MARGIN - 6);
            if (rw->y + nh > max_b) nh = max_b - rw->y;
            rw->w = nw; rw->h = nh;
        } else if ((btn & 1) && g_drag_win >= 0) {
            int32_t dw_w = 0, dw_h = 0;
            int32_t nx = mx - g_drag_off_x;
            int32_t ny = my - g_drag_off_y;
            if (g_drag_win < WIN_COUNT) {
                if (g_wins[g_drag_win].maximized) g_wins[g_drag_win].maximized = 0;
                dw_w = g_wins[g_drag_win].w; dw_h = g_wins[g_drag_win].h;
            } else {
                UserWinSlot *uw = uwin_get_slot(g_drag_win - WIN_COUNT);
                if (uw && uw->active) { dw_w = uw->w + 4; dw_h = uw->h + TITLEBAR_H + 2; }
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
        prev_btn = btn;

        uint64_t now = timer_ticks();
        int any_uwin = 0;
        for (int s = 0; s < MAX_USER_WINS; ++s) {
            UserWinSlot *uw = uwin_get_slot(s);
            if (uw && uw->active) { any_uwin = 1; break; }
        }
        if (now - last_refresh_tick >= (any_uwin ? 2u : 25u)) {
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
            fb_present_with_cursor(mx, my);
        } else if (cursor_only) {
            fb_present_cursor_move(mx, my);
        }

        if (!had_event) {
            __asm__ volatile("hlt");
        }
    }
}
