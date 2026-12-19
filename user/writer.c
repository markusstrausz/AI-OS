#include "libc.h"

#define WIN_W       720
#define WIN_H       520
#define MAX_LINES   160
#define LINE_CAP    96
#define VIS_ROWS    24
#define PAPER_X     22
#define PAPER_Y     42
#define PAPER_W     676
#define PAPER_H     448
#define TEXT_X      62
#define TEXT_COLS   76
#define ROW_H       18

#define COL_BG      0x0B1220
#define COL_TOPBAR  0x131F36
#define COL_BORDER  0x2A3F5F
#define COL_PAPER   0xF8FAFC
#define COL_PAPER_LN 0xE2E8F0
#define COL_CUR_LN  0xE0F2FE
#define COL_INK     0x0F172A
#define COL_INK_MUT 0x64748B
#define COL_ACCENT  0x38BDF8
#define COL_BLUE    0x1D4ED8
#define COL_PURPLE  0x7C3AED
#define COL_TEAL    0x0F766E

static UWindow g_win;
static char g_lines[MAX_LINES][LINE_CAP];
static int  g_line_cnt = 1;
static int  g_cur_ln = 0;
static int  g_cur_col = 0;
static int  g_scroll = 0;
static int  g_preview = 0;
static int  g_dirty = 0;
static char g_doc_path[128] = "/home/dokument.md";
static char g_status[80] = "Bereit";
static int  g_running = 1;
static int  g_picker = 0;
static char g_pick_paths[16][128];
static int  g_pick_cnt = 0;

static void scan_picker_files(void)
{
    g_pick_cnt = 0;
    const char *dirs[2] = { "/home", "/disk" };
    for (int d = 0; d < 2; ++d) {
        DirEntry ents[24];
        int n = sys_readdir(dirs[d], ents, 24);
        for (int i = 0; i < n && g_pick_cnt < 16; ++i) {
            if (ents[i].type == 1) {
                snprintf(g_pick_paths[g_pick_cnt++], 128, "%s/%s", dirs[d], ents[i].name);
            }
        }
    }
}

typedef struct {
    int32_t x, y, w, h;
    const char *label;
    uint32_t accent;
} Btn;

static const Btn g_btns[15] = {
    {  6,   8, 36, 24, "Neu",      0x64748B },
    { 45,   8, 46, 24, "Laden",    0x38BDF8 },
    { 94,   8, 76, 24, "Speichern",0x34D399 },
    {173,   8, 60, 24, "->HTML",   0xF472B6 },
    {237,   8, 26, 24, "H1",       0x60A5FA },
    {266,   8, 26, 24, "H2",       0x60A5FA },
    {295,   8, 46, 24, "Liste",    0xA78BFA },
    {344,   8, 46, 24, "Zitat",    0xA78BFA },
    {393,   8, 40, 24, "Fett",     0xFBBF24 },
    {436,   8, 30, 24, "---",      0x94A3B8 },
    {470,   8, 34, 24, "Kop",      0x38BDF8 },
    {507,   8, 40, 24, "Einf",     0xFBBF24 },
    {551,   8, 74, 24, "Vorschau", 0x38BDF8 },
    {629,   8, 40, 24, "Hoch",     0x475569 },
    {672,   8, 42, 24, "Runter",   0x475569 }
};

static int pt_in(int32_t px, int32_t py, int32_t rx, int32_t ry, int32_t rw, int32_t rh)
{
    return px >= rx && px < (rx + rw) && py >= ry && py < (ry + rh);
}

static void clear_doc(void)
{
    memset(g_lines, 0, sizeof(g_lines));
    g_line_cnt = 1;
    g_cur_ln = 0;
    g_cur_col = 0;
    g_scroll = 0;
}

static void load_text_into_doc(const char *txt, size_t len)
{
    clear_doc();
    size_t i = 0;
    while (i < len && g_line_cnt <= MAX_LINES) {
        int ln = g_line_cnt - 1;
        int col = 0;
        while (i < len && txt[i] != '\n') {
            char c = txt[i++];
            if (c == '\r') continue;
            if (c == '\t') c = ' ';
            if (col + 1 < LINE_CAP) {
                g_lines[ln][col++] = c;
            }
        }
        g_lines[ln][col] = '\0';
        if (i < len && txt[i] == '\n') {
            i++;
            if (g_line_cnt < MAX_LINES) g_line_cnt++;
        }
    }
    g_cur_ln = 0;
    g_cur_col = 0;
    g_scroll = 0;
    g_dirty = 0;
}

static void load_sample_doc(void)
{
    static const char sample[] =
        "# MariniOS Textverarbeitung\n"
        "\n"
        "Willkommen in **MariniOS Writer**, deinem schlanken Dokumenten-Editor.\n"
        "\n"
        "## Wichtige Funktionen\n"
        "- Formatierung fuer **Ueberschriften**, *Kursiv*, Listen und Zitate\n"
        "- Direktes Speichern ins VFS (/home) oder auf SATA FAT32 (/disk)\n"
        "- Ein-Klick-Export als fertige Webseite via [-> HTML]\n"
        "\n"
        "> Tipp: Schalte oben auf [Vorschau] um fuer die Leseansicht!\n"
        "---\n"
        "Viel Spass beim Schreiben auf MariniOS!\n";
    load_text_into_doc(sample, strlen(sample));
    snprintf(g_status, sizeof(g_status), "Beispieldokument geladen");
}

static int load_doc_file(const char *path)
{
    int fd = sys_open(path, O_RDONLY);
    if (fd < 0) return -1;
    char *buf = (char *)malloc(16384);
    if (!buf) { sys_close(fd); return -1; }
    size_t tot = 0;
    while (tot + 1 < 16384) {
        int64_t r = sys_read(fd, buf + tot, 16383 - tot);
        if (r <= 0) break;
        tot += (size_t)r;
    }
    sys_close(fd);
    buf[tot] = '\0';
    strncpy(g_doc_path, path, sizeof(g_doc_path) - 1);
    g_doc_path[sizeof(g_doc_path) - 1] = '\0';
    load_text_into_doc(buf, tot);
    free(buf);
    snprintf(g_status, sizeof(g_status), "Geladen: %s (%u B)", g_doc_path, (unsigned)tot);
    return 0;
}

static int save_doc_file(const char *path)
{
    int fd = sys_open(path, O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0) {
        snprintf(g_status, sizeof(g_status), "Fehler beim Speichern: %s", path);
        return -1;
    }
    size_t bytes = 0;
    for (int i = 0; i < g_line_cnt; ++i) {
        size_t l = strlen(g_lines[i]);
        if (l > 0) {
            sys_write(fd, g_lines[i], l);
            bytes += l;
        }
        if (i + 1 < g_line_cnt) {
            sys_write(fd, "\n", 1);
            bytes += 1;
        }
    }
    sys_close(fd);
    g_dirty = 0;
    snprintf(g_status, sizeof(g_status), "Gespeichert: %s (%u B)", path, (unsigned)bytes);
    return 0;
}

static void write_html_escaped(int fd, const char *s)
{
    int bold = 0, ital = 0;
    for (size_t i = 0; s[i]; ++i) {
        if (s[i] == '*' && s[i + 1] == '*') {
            sys_write(fd, bold ? "</b>" : "<b>", bold ? 4 : 3);
            bold = !bold;
            i++;
            continue;
        }
        if (s[i] == '*') {
            sys_write(fd, ital ? "</i>" : "<i>", ital ? 4 : 3);
            ital = !ital;
            continue;
        }
        if (s[i] == '&') sys_write(fd, "&amp;", 5);
        else if (s[i] == '<') sys_write(fd, "&lt;", 4);
        else if (s[i] == '>') sys_write(fd, "&gt;", 4);
        else sys_write(fd, &s[i], 1);
    }
    if (ital) sys_write(fd, "</i>", 4);
    if (bold) sys_write(fd, "</b>", 4);
}

static void export_to_html(void)
{
    const char *out_path = "/home/dokument.html";
    int fd = sys_open(out_path, O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0) {
        snprintf(g_status, sizeof(g_status), "HTML-Export fehlgeschlagen");
        return;
    }
    const char *hdr = "<!DOCTYPE html>\n<html><head><title>MariniOS Dokument</title></head>\n<body>\n";
    sys_write(fd, hdr, strlen(hdr));
    int in_list = 0;
    for (int i = 0; i < g_line_cnt; ++i) {
        const char *ln = g_lines[i];
        if (strncmp(ln, "- ", 2) == 0) {
            if (!in_list) { sys_write(fd, "<ul>\n", 5); in_list = 1; }
            sys_write(fd, "  <li>", 6);
            write_html_escaped(fd, ln + 2);
            sys_write(fd, "</li>\n", 6);
            continue;
        }
        if (in_list) { sys_write(fd, "</ul>\n", 6); in_list = 0; }
        if (ln[0] == '\0') continue;
        if (strcmp(ln, "---") == 0) {
            sys_write(fd, "<hr>\n", 5);
        } else if (strncmp(ln, "## ", 3) == 0) {
            sys_write(fd, "<h2>", 4); write_html_escaped(fd, ln + 3); sys_write(fd, "</h2>\n", 6);
        } else if (strncmp(ln, "# ", 2) == 0) {
            sys_write(fd, "<h1>", 4); write_html_escaped(fd, ln + 2); sys_write(fd, "</h1>\n", 6);
        } else if (strncmp(ln, "> ", 2) == 0) {
            sys_write(fd, "<p><i>", 6); write_html_escaped(fd, ln + 2); sys_write(fd, "</i></p>\n", 9);
        } else {
            sys_write(fd, "<p>", 3); write_html_escaped(fd, ln); sys_write(fd, "</p>\n", 5);
        }
    }
    if (in_list) sys_write(fd, "</ul>\n", 6);
    const char *ftr = "</body></html>\n";
    sys_write(fd, ftr, strlen(ftr));
    sys_close(fd);
    snprintf(g_status, sizeof(g_status), "Exportiert nach %s", out_path);
}

static void cycle_open_doc(void)
{
    static const char *candidates[4] = {
        "/home/dokument.md", "/home/notes.txt", "/disk/dokument.md", "/disk/notes.txt"
    };
    static int idx = 0;
    for (int tries = 0; tries < 4; ++tries) {
        idx = (idx + 1) % 4;
        if (load_doc_file(candidates[idx]) == 0) return;
    }
    load_sample_doc();
}

static void ensure_cursor_visible(void)
{
    if (g_cur_ln < 0) g_cur_ln = 0;
    if (g_cur_ln >= g_line_cnt) g_cur_ln = g_line_cnt - 1;
    int len = (int)strlen(g_lines[g_cur_ln]);
    if (g_cur_col < 0) g_cur_col = 0;
    if (g_cur_col > len) g_cur_col = len;
    if (g_cur_ln < g_scroll) g_scroll = g_cur_ln;
    if (g_cur_ln >= g_scroll + VIS_ROWS) g_scroll = g_cur_ln - VIS_ROWS + 1;
    if (g_scroll < 0) g_scroll = 0;
}

static void toggle_line_prefix(const char *pfx)
{
    char *ln = g_lines[g_cur_ln];
    size_t plen = strlen(pfx);
    if (strncmp(ln, pfx, plen) == 0) {
        memmove(ln, ln + plen, strlen(ln + plen) + 1);
        g_cur_col = (g_cur_col > (int)plen) ? g_cur_col - (int)plen : 0;
    } else {
        /* Strip existing block prefix if switching H1/H2/List/Quote */
        static const char *all[4] = { "## ", "# ", "- ", "> " };
        for (int i = 0; i < 4; ++i) {
            size_t al = strlen(all[i]);
            if (strncmp(ln, all[i], al) == 0) {
                memmove(ln, ln + al, strlen(ln + al) + 1);
                g_cur_col = (g_cur_col > (int)al) ? g_cur_col - (int)al : 0;
                break;
            }
        }
        size_t len = strlen(ln);
        if (len + plen + 1 < LINE_CAP) {
            memmove(ln + plen, ln, len + 1);
            memcpy(ln, pfx, plen);
            g_cur_col += (int)plen;
        }
    }
    g_dirty = 1;
    ensure_cursor_visible();
}

static void insert_str_at_cursor(const char *s)
{
    char *ln = g_lines[g_cur_ln];
    size_t slen = strlen(s);
    size_t len = strlen(ln);
    if (len + slen + 1 >= LINE_CAP) return;
    memmove(ln + g_cur_col + slen, ln + g_cur_col, len - (size_t)g_cur_col + 1);
    memcpy(ln + g_cur_col, s, slen);
    g_cur_col += (int)slen;
    g_dirty = 1;
}

static void copy_cur_line(int cut)
{
    const char *ln = g_lines[g_cur_ln];
    int n = sys_clip_set(ln, strlen(ln));
    if (cut) {
        g_lines[g_cur_ln][0] = '\0';
        g_cur_col = 0;
        g_dirty = 1;
        snprintf(g_status, sizeof(g_status), "Zeile ausgeschnitten (%d B)", n);
    } else {
        snprintf(g_status, sizeof(g_status), "Zeile kopiert (%d B)", n);
    }
}

static void handle_key(uint32_t key);

static void paste_from_clip(void)
{
    char cbuf[1024];
    int n = sys_clip_get(cbuf, sizeof(cbuf));
    if (n <= 0) {
        snprintf(g_status, sizeof(g_status), "Zwischenablage leer");
        return;
    }
    for (int i = 0; i < n; ++i) {
        if (cbuf[i] == '\r') continue;
        if (cbuf[i] == '\n' || (cbuf[i] >= 32 && cbuf[i] < 127)) {
            handle_key((uint32_t)(uint8_t)cbuf[i]);
        }
    }
    snprintf(g_status, sizeof(g_status), "Eingefuegt (%d B)", n);
}

static void handle_key(uint32_t key)
{
    if (key == 27) { /* ESC */
        g_running = 0;
        return;
    }
    if (key == 3 || key == 24) {
        copy_cur_line(key == 24);
        return;
    }
    if (key == 22 && !g_preview) {
        paste_from_clip();
        return;
    }
    if (key == KEY_UP) {
        if (g_preview) { if (g_scroll > 0) g_scroll--; return; }
        if (g_cur_ln > 0) g_cur_ln--;
        ensure_cursor_visible();
        return;
    }
    if (key == KEY_DOWN) {
        if (g_preview) { if (g_scroll + 1 < g_line_cnt) g_scroll++; return; }
        if (g_cur_ln + 1 < g_line_cnt) g_cur_ln++;
        ensure_cursor_visible();
        return;
    }
    if (g_preview) return;

    if (key == KEY_LEFT) {
        if (g_cur_col > 0) g_cur_col--;
        else if (g_cur_ln > 0) { g_cur_ln--; g_cur_col = (int)strlen(g_lines[g_cur_ln]); }
        ensure_cursor_visible();
        return;
    }
    if (key == KEY_RIGHT) {
        int len = (int)strlen(g_lines[g_cur_ln]);
        if (g_cur_col < len) g_cur_col++;
        else if (g_cur_ln + 1 < g_line_cnt) { g_cur_ln++; g_cur_col = 0; }
        ensure_cursor_visible();
        return;
    }
    if (key == '\b' || key == 127) {
        if (g_cur_col > 0) {
            char *ln = g_lines[g_cur_ln];
            size_t len = strlen(ln);
            memmove(ln + g_cur_col - 1, ln + g_cur_col, len - (size_t)g_cur_col + 1);
            g_cur_col--;
            g_dirty = 1;
        } else if (g_cur_ln > 0) {
            char *prev = g_lines[g_cur_ln - 1];
            char *cur = g_lines[g_cur_ln];
            size_t plen = strlen(prev), clen = strlen(cur);
            if (plen + clen + 1 < LINE_CAP) {
                memcpy(prev + plen, cur, clen + 1);
                for (int i = g_cur_ln; i + 1 < g_line_cnt; ++i) {
                    memcpy(g_lines[i], g_lines[i + 1], LINE_CAP);
                }
                g_line_cnt--;
                g_cur_ln--;
                g_cur_col = (int)plen;
                g_dirty = 1;
            }
        }
        ensure_cursor_visible();
        return;
    }
    if (key == '\n' || key == '\r') {
        if (g_line_cnt >= MAX_LINES) return;
        for (int i = g_line_cnt; i > g_cur_ln + 1; --i) {
            memcpy(g_lines[i], g_lines[i - 1], LINE_CAP);
        }
        g_line_cnt++;
        char *cur = g_lines[g_cur_ln];
        char *nxt = g_lines[g_cur_ln + 1];
        size_t tail = strlen(cur + g_cur_col);
        memcpy(nxt, cur + g_cur_col, tail + 1);
        cur[g_cur_col] = '\0';
        g_cur_ln++;
        g_cur_col = 0;
        g_dirty = 1;
        ensure_cursor_visible();
        return;
    }
    if (key >= 32 && key < 127) {
        char *ln = g_lines[g_cur_ln];
        size_t len = strlen(ln);
        if (len + 1 < LINE_CAP) {
            memmove(ln + g_cur_col + 1, ln + g_cur_col, len - (size_t)g_cur_col + 1);
            ln[g_cur_col] = (char)key;
            g_cur_col++;
            g_dirty = 1;
            ensure_cursor_visible();
        }
    }
}

static void draw_inline_rich(int32_t x, int32_t y, const char *s, uint32_t base_col, int max_chars)
{
    int bold = 0, ital = 0, col = 0;
    for (int i = 0; s[i] && col < max_chars; ++i) {
        if (s[i] == '*' && s[i + 1] == '*') { bold = !bold; i++; continue; }
        if (s[i] == '*') { ital = !ital; continue; }
        char ch[2] = { s[i], '\0' };
        uint32_t fg = bold ? COL_BLUE : (ital ? COL_PURPLE : base_col);
        uwin_text(&g_win, x, y, fg, 1, ch);
        if (bold) uwin_text(&g_win, x + 1, y, fg, 1, ch);
        x += 8;
        col++;
    }
}

static void render_ui(void)
{
    uwin_clear(&g_win, COL_BG);

    /* Top toolbar */
    uwin_rect(&g_win, 0, 0, WIN_W, 38, COL_TOPBAR);
    uwin_rect(&g_win, 0, 38, WIN_W, 1, COL_BORDER);
    for (int i = 0; i < 15; ++i) {
        const char *lbl = (i == 12 && g_preview) ? "Editor" : g_btns[i].label;
        uint32_t bg = (i == 12 && g_preview) ? 0x1D4ED8 : 0x1E293B;
        uwin_rect(&g_win, g_btns[i].x, g_btns[i].y, g_btns[i].w, g_btns[i].h, bg);
        uwin_rect_outline(&g_win, g_btns[i].x, g_btns[i].y, g_btns[i].w, g_btns[i].h, g_btns[i].accent);
        int tw = (int)strlen(lbl) * 8;
        int tx = g_btns[i].x + (g_btns[i].w - tw) / 2;
        if (tx < g_btns[i].x + 2) tx = g_btns[i].x + 2;
        uwin_text(&g_win, tx, g_btns[i].y + 8, 0xF1F5F9, 1, lbl);
    }

    /* Paper shadow + sheet */
    uwin_rect(&g_win, PAPER_X + 4, PAPER_Y + 4, PAPER_W, PAPER_H, 0x050912);
    uwin_rect(&g_win, PAPER_X, PAPER_Y, PAPER_W, PAPER_H, COL_PAPER);
    uwin_rect_outline(&g_win, PAPER_X, PAPER_Y, PAPER_W, PAPER_H, 0xCBD5E1);

    if (!g_preview) {
        /* Margin gutter */
        uwin_rect(&g_win, PAPER_X + 1, PAPER_Y + 1, 34, PAPER_H - 2, 0xF1F5F9);
        uwin_rect(&g_win, PAPER_X + 35, PAPER_Y + 1, 1, PAPER_H - 2, COL_PAPER_LN);

        for (int r = 0; r < VIS_ROWS; ++r) {
            int ln = g_scroll + r;
            if (ln >= g_line_cnt) break;
            int32_t ry = PAPER_Y + 8 + r * ROW_H;

            if (ln == g_cur_ln) {
                uwin_rect(&g_win, PAPER_X + 36, ry - 2, PAPER_W - 38, ROW_H, COL_CUR_LN);
            }
            char lnum[8];
            snprintf(lnum, sizeof(lnum), "%3d", ln + 1);
            uwin_text(&g_win, PAPER_X + 6, ry + 3, COL_INK_MUT, 1, lnum);

            const char *txt = g_lines[ln];
            uint32_t col = COL_INK;
            if (strncmp(txt, "# ", 2) == 0) col = COL_BLUE;
            else if (strncmp(txt, "## ", 3) == 0) col = COL_TEAL;
            else if (strncmp(txt, "> ", 2) == 0) col = COL_PURPLE;
            else if (strncmp(txt, "- ", 2) == 0) col = 0x0369A1;

            char vis[TEXT_COLS + 1];
            strncpy(vis, txt, TEXT_COLS);
            vis[TEXT_COLS] = '\0';
            uwin_text(&g_win, TEXT_X, ry + 3, col, 1, vis);

            if (ln == g_cur_ln) {
                int cpos = g_cur_col;
                if (cpos > TEXT_COLS) cpos = TEXT_COLS;
                uwin_rect(&g_win, TEXT_X + cpos * 8, ry + 1, 2, 13, COL_BLUE);
            }
        }
    } else {
        /* Rich formatted reading preview */
        int32_t ry = PAPER_Y + 14;
        for (int i = g_scroll; i < g_line_cnt && ry < PAPER_Y + PAPER_H - 18; ++i) {
            const char *ln = g_lines[i];
            if (strcmp(ln, "---") == 0) {
                uwin_rect(&g_win, PAPER_X + 24, ry + 6, PAPER_W - 48, 2, 0xCBD5E1);
                ry += 16;
            } else if (strncmp(ln, "# ", 2) == 0) {
                char vis[39];
                strncpy(vis, ln + 2, 38); vis[38] = '\0';
                uwin_text(&g_win, PAPER_X + 24, ry, 0x0F172A, 2, vis);
                uwin_text(&g_win, PAPER_X + 25, ry, 0x0F172A, 2, vis);
                uwin_rect(&g_win, PAPER_X + 24, ry + 19, PAPER_W - 48, 2, COL_ACCENT);
                ry += 28;
            } else if (strncmp(ln, "## ", 3) == 0) {
                uwin_rect(&g_win, PAPER_X + 24, ry, 4, 15, COL_BLUE);
                draw_inline_rich(PAPER_X + 34, ry + 3, ln + 3, COL_BLUE, 72);
                ry += 22;
            } else if (strncmp(ln, "- ", 2) == 0) {
                uwin_circle(&g_win, PAPER_X + 36, ry + 6, 3, COL_TEAL);
                draw_inline_rich(PAPER_X + 48, ry + 2, ln + 2, COL_INK, 70);
                ry += 18;
            } else if (strncmp(ln, "> ", 2) == 0) {
                uwin_rect(&g_win, PAPER_X + 26, ry, 3, 15, COL_PURPLE);
                uwin_rect(&g_win, PAPER_X + 30, ry, PAPER_W - 60, 15, 0xF3E8FF);
                draw_inline_rich(PAPER_X + 38, ry + 3, ln + 2, 0x4C1D95, 70);
                ry += 20;
            } else if (ln[0] == '\0') {
                ry += 12;
            } else {
                draw_inline_rich(PAPER_X + 24, ry + 2, ln, COL_INK, 74);
                ry += 18;
            }
        }
    }

    /* Bottom status bar */
    uwin_rect(&g_win, 0, WIN_H - 24, WIN_W, 24, COL_TOPBAR);
    uwin_rect(&g_win, 0, WIN_H - 24, WIN_W, 1, COL_BORDER);
    int words = 0, chars = 0;
    for (int i = 0; i < g_line_cnt; ++i) {
        int in_w = 0;
        for (int j = 0; g_lines[i][j]; ++j) {
            chars++;
            if (g_lines[i][j] != ' ') {
                if (!in_w) { words++; in_w = 1; }
            } else in_w = 0;
        }
    }
    char foot[128];
    snprintf(foot, sizeof(foot), "%s%s | Z:%d/%d W:%d C:%d | %s | ESC",
             g_doc_path, g_dirty ? "*" : "", g_cur_ln + 1, g_line_cnt,
             words, chars, g_status);
    foot[87] = '\0';
    uwin_text(&g_win, 10, WIN_H - 16, 0xCBD5E1, 1, foot);

    if (g_picker) {
        int32_t px = 140, py = 74, pw = 440, ph = 370;
        uwin_rect(&g_win, px + 4, py + 4, pw, ph, 0x020617);
        uwin_rect(&g_win, px, py, pw, ph, 0x131F36);
        uwin_rect_outline(&g_win, px, py, pw, ph, 0x38BDF8);
        uwin_text(&g_win, px + 14, py + 12, 0x38BDF8, 1, "Datei waehlen (/home & /disk) oder auf /disk sichern");
        uwin_rect(&g_win, px + pw - 28, py + 8, 20, 18, 0x7F1D1D);
        uwin_text(&g_win, px + pw - 22, py + 13, 0xFFFFFF, 1, "x");
        for (int i = 0; i < g_pick_cnt && i < 12; ++i) {
            int32_t ry = py + 38 + i * 24;
            uwin_rect(&g_win, px + 12, ry, pw - 24, 21, 0x1E293B);
            uwin_rect_outline(&g_win, px + 12, ry, pw - 24, 21, 0x334155);
            uwin_text(&g_win, px + 20, ry + 7, 0xE2E8F0, 1, g_pick_paths[i]);
        }
        uwin_rect(&g_win, px + 12, py + ph - 34, 200, 24, 0x065F46);
        uwin_rect_outline(&g_win, px + 12, py + ph - 34, 200, 24, 0x34D399);
        uwin_text(&g_win, px + 22, py + ph - 26, 0xFFFFFF, 1, "Save /disk/dokument.md");
        uwin_rect(&g_win, px + 224, py + ph - 34, 140, 24, 0x1E293B);
        uwin_rect_outline(&g_win, px + 224, py + ph - 34, 140, 24, 0x64748B);
        uwin_text(&g_win, px + 252, py + ph - 26, 0xE2E8F0, 1, "Abbrechen");
    }

    uwin_flush(&g_win);
}

static void handle_mouse(int32_t mx, int32_t my)
{
    if (g_picker) {
        int32_t px = 140, py = 74, pw = 440, ph = 370;
        if (pt_in(mx, my, px + pw - 28, py + 8, 20, 18) || pt_in(mx, my, px + 224, py + ph - 34, 140, 24)) {
            g_picker = 0; return;
        }
        if (pt_in(mx, my, px + 12, py + ph - 34, 200, 24)) {
            strncpy(g_doc_path, "/disk/dokument.md", sizeof(g_doc_path) - 1);
            save_doc_file(g_doc_path);
            g_picker = 0; return;
        }
        for (int i = 0; i < g_pick_cnt && i < 12; ++i) {
            if (pt_in(mx, my, px + 12, py + 38 + i * 24, pw - 24, 21)) {
                load_doc_file(g_pick_paths[i]);
                g_picker = 0; return;
            }
        }
        return;
    }

    for (int i = 0; i < 15; ++i) {
        if (pt_in(mx, my, g_btns[i].x, g_btns[i].y, g_btns[i].w, g_btns[i].h)) {
            if (i == 0) {
                clear_doc();
                snprintf(g_doc_path, sizeof(g_doc_path), "/home/dokument.md");
                snprintf(g_status, sizeof(g_status), "Neues Dokument");
                g_preview = 0;
            } else if (i == 1) {
                scan_picker_files();
                if (g_pick_cnt > 0) g_picker = 1;
                else cycle_open_doc();
            } else if (i == 2) {
                save_doc_file(g_doc_path);
            } else if (i == 3) {
                export_to_html();
            } else if (i == 4) {
                toggle_line_prefix("# ");
            } else if (i == 5) {
                toggle_line_prefix("## ");
            } else if (i == 6) {
                toggle_line_prefix("- ");
            } else if (i == 7) {
                toggle_line_prefix("> ");
            } else if (i == 8) {
                insert_str_at_cursor("**Fett**");
            } else if (i == 9) {
                snprintf(g_lines[g_cur_ln], LINE_CAP, "---");
                g_cur_col = 3;
                g_dirty = 1;
            } else if (i == 10) {
                copy_cur_line(0);
            } else if (i == 11) {
                if (!g_preview) paste_from_clip();
            } else if (i == 12) {
                g_preview = !g_preview;
            } else if (i == 13) {
                if (g_scroll > 0) g_scroll--;
            } else if (i == 14) {
                if (g_scroll + 1 < g_line_cnt) g_scroll++;
            }
            return;
        }
    }

    if (!g_preview && pt_in(mx, my, PAPER_X + 36, PAPER_Y + 6, PAPER_W - 40, PAPER_H - 12)) {
        int r = (my - (PAPER_Y + 8)) / ROW_H;
        int ln = g_scroll + r;
        if (ln >= g_line_cnt) ln = g_line_cnt - 1;
        if (ln < 0) ln = 0;
        g_cur_ln = ln;
        int col = (mx - TEXT_X + 4) / 8;
        int len = (int)strlen(g_lines[ln]);
        if (col < 0) col = 0;
        if (col > len) col = len;
        g_cur_col = col;
    }
}

int main(int argc, char **argv)
{
    if (uwin_open(&g_win, "MariniOS Writer (Textverarbeitung)", WIN_W, WIN_H) < 0) {
        printf("writer: cannot open GUI window\n");
        return 1;
    }

    if (argc > 1 && argv[1] && argv[1][0]) {
        if (load_doc_file(argv[1]) != 0) {
            clear_doc();
            strncpy(g_doc_path, argv[1], sizeof(g_doc_path) - 1);
            snprintf(g_status, sizeof(g_status), "Neue Datei: %s", g_doc_path);
        }
    } else if (load_doc_file("/home/dokument.md") != 0) {
        load_sample_doc();
    }

    render_ui();

    while (g_running) {
        WinEvent ev;
        int dirty = 0;
        while (uwin_poll(&g_win, &ev) == 1) {
            if (ev.type == EV_CLOSE) {
                g_running = 0;
                break;
            } else if (ev.type == EV_KEY) {
                if (g_picker && ev.key == 27) { g_picker = 0; dirty = 1; continue; }
                handle_key(ev.key);
                dirty = 1;
            } else if (ev.type == EV_WHEEL) {
                g_scroll -= ev.y * 2;
                if (g_scroll < 0) g_scroll = 0;
                if (g_scroll >= g_line_cnt) g_scroll = (g_line_cnt > 0) ? (g_line_cnt - 1) : 0;
                dirty = 1;
            } else if (ev.type == EV_MOUSE && ev.btn) {
                handle_mouse(ev.x, ev.y);
                dirty = 1;
            }
        }
        if (dirty && g_running) render_ui();
        sys_sleep(20);
    }

    uwin_destroy(&g_win);
    return 0;
}
