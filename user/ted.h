#ifndef AIOS_TED_H
#define AIOS_TED_H

/* Shared by Writer and HTML Studio: text editing, clipboard, files and the file dialog. */

#include "libc.h"
#define TE_ALLOC(n)      malloc(n)
#define TE_FREE(p)       free(p)
#define TE_MOVE(d, s, n) memmove((d), (s), (n))
#include "../kernel/src/lib/textedit.h"

#define TED_MAX (256 * 1024)

#pragma clang diagnostic ignored "-Wunused-function" /* not every program needs all of it */

static TextEd g_ed;
static char **g_lines;          /* the text split into lines (UTF-8) */
static char  *g_lines_buf;
static int    g_line_cnt = 1, g_cur_ln = 0;
static char   g_status[120] = "Bereit";
static int    g_ask = 0;        /* an action waits for its confirmation */

/* Splits the text again; call after every change */
static void ted_sync(void)
{
    static char *none[2] = { "", 0 };
    if (g_lines && g_lines != none) { free(g_lines); free(g_lines_buf); }
    g_line_cnt = te_lines(&g_ed);
    g_cur_ln = te_line_of(&g_ed, g_ed.cur);
    g_lines = (char **)malloc(((size_t)g_line_cnt + 1) * sizeof(char *));
    g_lines_buf = (char *)malloc((size_t)g_ed.n + 1);
    if (!g_lines || !g_lines_buf) { free(g_lines); free(g_lines_buf); g_lines = none; g_line_cnt = 1; return; }
    memcpy(g_lines_buf, g_ed.b, (size_t)g_ed.n + 1);
    int l = 0;
    g_lines[l++] = g_lines_buf;
    for (int i = 0; i < g_ed.n; ++i)
        if (g_lines_buf[i] == '\n') { g_lines_buf[i] = '\0'; g_lines[l++] = g_lines_buf + i + 1; }
    g_lines[l] = 0;
}

/* One line in Latin-1, one byte per character, for code that draws letter by letter */
static const char *ted_latin(const char *s)
{
    static char out[512];
    int n = 0;
    while (*s && n < 511) {
        uint8_t c = (uint8_t)*s++;
        if (c >= 0x80) {
            uint8_t d = (uint8_t)*s;
            c = (c == 0xC2 || c == 0xC3) && (d & 0xC0) == 0x80 ? (uint8_t)((c << 6) | (d & 63)) : (uint8_t)'?';
            while (((uint8_t)*s & 0xC0) == 0x80) ++s;
        }
        out[n++] = c == '\t' ? ' ' : (char)c;
    }
    out[n] = '\0';
    return out;
}

/* Asks once before unsaved text is lost */
static int ted_may_discard(int action)
{
    if (!te_dirty(&g_ed) || g_ask == action) { g_ask = 0; return 1; }
    g_ask = action;
    snprintf(g_status, sizeof(g_status), "Nicht gespeichert! Nochmal = verwerfen");
    return 0;
}

static int ted_load(const char *path)
{
    int fd = sys_open(path, O_RDONLY);
    if (fd < 0) return -1;
    char *buf = (char *)malloc(TED_MAX + 1);
    if (!buf) { sys_close(fd); return -1; }
    size_t tot = 0;
    int64_t r = 0;
    while (tot <= TED_MAX && (r = sys_read(fd, buf + tot, TED_MAX + 1 - tot)) > 0) tot += (size_t)r;
    sys_close(fd);
    int ok = tot <= TED_MAX && te_set(&g_ed, buf, (int)tot);
    free(buf);
    if (!ok) { snprintf(g_status, sizeof(g_status), "Datei zu groß (ueber %d KB)", TED_MAX / 1024); return -2; }
    snprintf(g_status, sizeof(g_status), "Geladen (%u B)", (unsigned)tot);
    return 0;
}

static int ted_save(const char *path)
{
    size_t n = 0;
    char *t = te_export(&g_ed, &n);
    int fd = t ? sys_open(path, O_WRONLY | O_CREAT | O_TRUNC) : -1;
    int bad = fd < 0;
    for (size_t o = 0; !bad && o < n; ) {
        int64_t w = sys_write(fd, t + o, n - o);
        if (w <= 0) bad = 1; else o += (size_t)w;
    }
    if (fd >= 0 && sys_close(fd) != 0) bad = 1; /* the file reaches the disk here */
    free(t);
    if (bad) { snprintf(g_status, sizeof(g_status), "NICHT gespeichert: %s", path); return -1; }
    te_mark_saved(&g_ed);
    snprintf(g_status, sizeof(g_status), "Gespeichert (%u B)", (unsigned)n);
    return 0;
}

/* Ctrl+C/X/V; without a selection C and X take the whole line */
static int ted_clip_key(TextEd *t, uint32_t k)
{
    if (k == 3 || k == 24) {
        int a = te_sel_a(t), n = te_sel_b(t) - a;
        if (n == 0) {
            a = te_line_start(t, t->cur);
            int e = te_line_end(t, t->cur);
            n = (e < t->n ? e + 1 : e) - a;
        }
        if (n == 0) return 1;
        if (sys_clip_set(t->b + a, (size_t)n) < 0) { snprintf(g_status, sizeof(g_status), "Zu viel Text zum Kopieren"); return 1; }
        if (k == 24) { (void)te_replace(t, a, n, 0, 0, TE_OTHER); te_show(t); }
        snprintf(g_status, sizeof(g_status), "%s: %d Zeichen", k == 24 ? "Ausgeschnitten" : "Kopiert", n);
        return 1;
    }
    if (k == 22) {
        int n = sys_clip_get(0, 0);
        char *s = n > 0 ? (char *)malloc((size_t)n + 1) : 0;
        if (s) n = sys_clip_get(s, (size_t)n + 1);
        if (!s || n <= 0) snprintf(g_status, sizeof(g_status), "Zwischenablage leer");
        else if (!te_insert(t, s, n)) snprintf(g_status, sizeof(g_status), "Kein Platz: Text zu lang");
        else snprintf(g_status, sizeof(g_status), "Eingefügt: %d Zeichen", n);
        free(s);
        te_show(t);
        return 1;
    }
    return 0;
}

/* ---- file dialog ---- */
#define TED_DLG_W 460
static int g_dlg_rows = 10; /* rows of the list, as many as fit */
static int32_t ted_dlg_h(const UWindow *w)
{
    int32_t h = w->h - 30 < 402 ? w->h - 30 : 402;
    if (h < 210) h = 210;
    g_dlg_rows = (int)((h - 162) / 24);
    return h;
}
static int32_t ted_dlg_y(const UWindow *w) { int32_t y = (w->h - ted_dlg_h(w)) / 2; return y > 26 ? y : 26; }
static int      g_dlg = 0, g_dlg_n = 0, g_dlg_top = 0;
static char     g_dlg_dir[128] = "/home";
static DirEntry *g_dlg_ents = 0;
static TextEd   g_dlg_name;

static int ted_in(int32_t px, int32_t py, int32_t x, int32_t y, int32_t w, int32_t h) { return px >= x && px < x + w && py >= y && py < y + h; }

static void ted_dlg_list(const char *dir)
{
    if (dir != g_dlg_dir) snprintf(g_dlg_dir, sizeof(g_dlg_dir), "%s", dir);
    if (!g_dlg_ents) g_dlg_ents = (DirEntry *)malloc(256 * sizeof(DirEntry));
    g_dlg_top = 0;
    g_dlg_n = g_dlg_ents ? sys_readdir(g_dlg_dir, g_dlg_ents, 256) : 0;
    if (g_dlg_n < 0) g_dlg_n = 0;
}

static void ted_dlg_open(const char *path)
{
    if (!g_dlg_name.max) te_init(&g_dlg_name, 120);
    (void)te_set(&g_dlg_name, path, (int)strlen(path));
    te_goto(&g_dlg_name, g_dlg_name.n, 0);
    char dir[128];
    snprintf(dir, sizeof(dir), "%s", path);
    char *e = strrchr(dir, '/');
    if (e && e != dir) *e = '\0'; else snprintf(dir, sizeof(dir), "/home");
    ted_dlg_list(dir);
    g_status[0] = '\0';
    g_dlg = 1;
}

static void ted_dlg_name_dir(void) /* keep the file name, change its folder */
{
    char p[260];
    const char *n = strrchr(g_dlg_name.b, '/');
    snprintf(p, sizeof(p), "%s/%s", g_dlg_dir[1] ? g_dlg_dir : "", n ? n + 1 : g_dlg_name.b);
    (void)te_set(&g_dlg_name, p, (int)strlen(p));
    te_goto(&g_dlg_name, g_dlg_name.n, 0);
}

static const char *const g_dlg_roots[3] = { "/home", "/disk", "/usb" };

static void ted_dlg_draw(UWindow *w)
{
    if (!g_dlg) return;
    int32_t x = (w->w - TED_DLG_W) / 2, y = ted_dlg_y(w);
    uwin_rect(w, x + 4, y + 4, TED_DLG_W, ted_dlg_h(w), 0x020617);
    uwin_rect(w, x, y, TED_DLG_W, ted_dlg_h(w), 0x131F36);
    uwin_rect_outline(w, x, y, TED_DLG_W, ted_dlg_h(w), 0x38BDF8);
    for (int i = 0; i < 3; ++i) {
        FileStat fs;
        int there = sys_stat(g_dlg_roots[i], &fs) == 0, cur = strncmp(g_dlg_dir, g_dlg_roots[i], strlen(g_dlg_roots[i])) == 0;
        uwin_rect(w, x + 12 + i * 66, y + 10, 60, 22, cur ? 0x1D4ED8 : 0x1E293B);
        uwin_rect_outline(w, x + 12 + i * 66, y + 10, 60, 22, there ? 0x38BDF8 : 0x334155);
        uwin_text(w, x + 22 + i * 66, y + 17, there ? 0xFFFFFF : 0x64748B, 1, g_dlg_roots[i]);
    }
    uwin_text(w, x + 216, y + 17, 0x94A3B8, 1, "Datei anklicken = laden");
    uwin_rect(w, x + TED_DLG_W - 28, y + 10, 20, 22, 0x7F1D1D);
    uwin_text(w, x + TED_DLG_W - 22, y + 17, 0xFFFFFF, 1, "x");
    int rows = g_dlg_n + 1; /* the first one is ".." */
    for (int r = 0; r < g_dlg_rows && g_dlg_top + r < rows; ++r) {
        int i = g_dlg_top + r - 1;
        int32_t ry = y + 40 + r * 24;
        char t[80];
        if (i < 0) snprintf(t, sizeof(t), "..  (%s)", g_dlg_dir);
        else snprintf(t, sizeof(t), "%s%s", g_dlg_ents[i].name, g_dlg_ents[i].type == 2 ? "/" : "");
        t[52] = '\0';
        uwin_rect(w, x + 12, ry, TED_DLG_W - 24, 21, 0x1E293B);
        uwin_text(w, x + 20, ry + 7, i < 0 || g_dlg_ents[i].type == 2 ? 0xFBBF24 : 0xE2E8F0, 1, t);
    }
    int32_t ny = y + ted_dlg_h(w) - 106;
    char more[60];
    snprintf(more, sizeof(more), rows > g_dlg_rows ? "%d Einträge, Mausrad blättert. Speichern unter:" : "Speichern unter:", g_dlg_n);
    uwin_text(w, x + 12, ny, 0x94A3B8, 1, more);
    uwin_rect(w, x + 12, ny + 14, TED_DLG_W - 24, 24, 0x0B1220);
    uwin_rect_outline(w, x + 12, ny + 14, TED_DLG_W - 24, 24, 0x38BDF8);
    g_dlg_name.rows = 1;
    g_dlg_name.cols = (TED_DLG_W - 40) / 8;
    te_show(&g_dlg_name);
    char v[80];
    int sa, sb;
    (void)te_view(&g_dlg_name, 0, v, sizeof(v), &sa, &sb);
    if (sb > sa) uwin_rect(w, x + 20 + sa * 8, ny + 18, (sb - sa) * 8, 16, 0x1E4A8A);
    for (int i = 0; v[i]; ++i) { char c[2] = { v[i], 0 }; uwin_text(w, x + 20 + i * 8, ny + 22, 0xFFFFFF, 1, c); }
    uwin_rect(w, x + 20 + (te_col_of(&g_dlg_name, g_dlg_name.cur) - g_dlg_name.left) * 8 - 1, ny + 18, 2, 16, 0xFFFFFF);
    uwin_rect(w, x + 12, ny + 48, 120, 26, 0x065F46);
    uwin_rect_outline(w, x + 12, ny + 48, 120, 26, 0x34D399);
    uwin_text(w, x + 36, ny + 57, 0xFFFFFF, 1, "Speichern");
    uwin_rect(w, x + 144, ny + 48, 120, 26, 0x1E293B);
    uwin_rect_outline(w, x + 144, ny + 48, 120, 26, 0x64748B);
    uwin_text(w, x + 168, ny + 57, 0xE2E8F0, 1, "Abbrechen");
    char st[54];
    snprintf(st, sizeof(st), "%s", g_status);
    uwin_text(w, x + 12, ny + 84, 0xFBBF24, 1, st);
}

/* 1 = load the file in path, 2 = save under path, 0 = nothing (yet) */
static int ted_dlg_click(UWindow *w, int32_t mx, int32_t my, char *path, size_t cap)
{
    int32_t x = (w->w - TED_DLG_W) / 2, y = ted_dlg_y(w), ny = y + ted_dlg_h(w) - 106;
    if (ted_in(mx, my, x + TED_DLG_W - 28, y + 10, 20, 22) || ted_in(mx, my, x + 144, ny + 48, 120, 26)) { g_dlg = 0; return 0; }
    for (int i = 0; i < 3; ++i)
        if (ted_in(mx, my, x + 12 + i * 66, y + 10, 60, 22)) { ted_dlg_list(g_dlg_roots[i]); ted_dlg_name_dir(); return 0; }
    for (int r = 0; r < g_dlg_rows && g_dlg_top + r < g_dlg_n + 1; ++r) {
        if (!ted_in(mx, my, x + 12, y + 40 + r * 24, TED_DLG_W - 24, 21)) continue;
        int i = g_dlg_top + r - 1;
        char p[200];
        if (i < 0) {
            snprintf(p, sizeof(p), "%s", g_dlg_dir);
            char *e = strrchr(p, '/');
            if (e == p) e[1] = '\0'; else if (e) *e = '\0';
            ted_dlg_list(p);
            ted_dlg_name_dir();
            return 0;
        }
        snprintf(p, sizeof(p), "%s/%s", g_dlg_dir[1] ? g_dlg_dir : "", g_dlg_ents[i].name);
        if (strlen(p) >= 127) { snprintf(g_status, sizeof(g_status), "Name zu lang"); return 0; }
        if (g_dlg_ents[i].type == 2) { ted_dlg_list(p); ted_dlg_name_dir(); return 0; }
        snprintf(path, cap, "%s", p);
        return 1;
    }
    if (ted_in(mx, my, x + 12, ny + 14, TED_DLG_W - 24, 24)) { te_mouse_down(&g_dlg_name, 0, (mx - x - 20 + 4) / 8, sys_uptime()); te_mouse_up(&g_dlg_name); return 0; }
    if (ted_in(mx, my, x + 12, ny + 48, 120, 26)) { snprintf(path, cap, "%s", g_dlg_name.b); return 2; }
    return 0;
}

/* Returns 2 for Enter = save */
static int ted_dlg_key(uint32_t k, char *path, size_t cap)
{
    if (k == 27) { g_dlg = 0; return 0; }
    if (k == '\n' || k == '\r') { snprintf(path, cap, "%s", g_dlg_name.b); return 2; }
    if (k == 22) {
        char one[121];
        int n = sys_clip_get(one, sizeof(one)), m = 0;
        while (m < n && one[m] != '\n' && one[m] != '\r') ++m;
        if (m > 0) (void)te_insert(&g_dlg_name, one, m);
        return 0;
    }
    if (!ted_clip_key(&g_dlg_name, k)) (void)te_key(&g_dlg_name, k);
    return 0;
}

/* Saves under a new name; asks before it replaces another file */
static int ted_save_as(char *cur_path, size_t cap, const char *path)
{
    FileStat fs;
    if (path[0] != '/' || !path[1] || path[strlen(path) - 1] == '/') { snprintf(g_status, sizeof(g_status), "Bitte den ganzen Pfad angeben, z. B. /usb/text.md"); return -1; }
    if (strcmp(path, cur_path) != 0 && sys_stat(path, &fs) == 0 && g_ask != 9) {
        g_ask = 9;
        snprintf(g_status, sizeof(g_status), "Die Datei gibt es schon. Nochmal = ersetzen");
        return -1;
    }
    g_ask = 0;
    if (ted_save(path) != 0) return -1;
    if (path != cur_path) snprintf(cur_path, cap, "%s", path);
    g_dlg = 0;
    return 0;
}

static void ted_dlg_wheel(int dz)
{
    g_dlg_top -= dz * 3;
    if (g_dlg_top > g_dlg_n + 1 - g_dlg_rows) g_dlg_top = g_dlg_n + 1 - g_dlg_rows;
    if (g_dlg_top < 0) g_dlg_top = 0;
}

#endif
