#include "ted.h"
#include "umenu.h"

#define START_W     724
#define START_H     524
#define WIN_W       (g_win.w)          /* everything follows the size of the window */
#define WIN_H       (g_win.h)
#define PAPER_X     14
#define PAPER_Y     34
#define PAPER_W     (WIN_W - 28)
#define PAPER_H     (WIN_H - 68)
#define VIS_ROWS    ((PAPER_H - 12) / ROW_H)
#define TEXT_X      54
#define TEXT_COLS   (((PAPER_W - 48) / 8) < 250 ? (PAPER_W - 48) / 8 : 250)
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
static int  g_preview = 0;
static char g_doc_path[128] = "/home/dokument.md";
static int  g_running = 1;

enum { M_NEW = 1, M_OPEN, M_SAVE, M_SAVEAS, M_HTML, M_QUIT, M_UNDO, M_REDO, M_CUT, M_COPY, M_PASTE, M_ALL,
       M_H1, M_H2, M_LIST, M_QUOTE, M_BOLD, M_LINE, M_PREVIEW };
static const MbItem m_file[] = {
    { "Neu", 0, M_NEW }, { "Öffnen ...", 0, M_OPEN }, { "Speichern", "Strg+S", M_SAVE }, { "Speichern unter ...", 0, M_SAVEAS }, { "-", 0, 0 },
    { "Als Webseite ausgeben (HTML)", 0, M_HTML }, { "-", 0, 0 }, { "Beenden", "Esc", M_QUIT }, { 0, 0, 0 }
};
static const MbItem m_edit[] = {
    { "Rückgängig", "Strg+Z", M_UNDO }, { "Wiederholen", "Strg+Y", M_REDO }, { "-", 0, 0 },
    { "Ausschneiden", "Strg+X", M_CUT }, { "Kopieren", "Strg+C", M_COPY }, { "Einfügen", "Strg+V", M_PASTE }, { "-", 0, 0 },
    { "Alles markieren", "Strg+A", M_ALL }, { 0, 0, 0 }
};
static const MbItem m_format[] = {
    { "Überschrift 1", "#", M_H1 }, { "Überschrift 2", "##", M_H2 }, { "Liste", "-", M_LIST }, { "Zitat", ">", M_QUOTE },
    { "Fett", "**", M_BOLD }, { "Trennlinie", "---", M_LINE }, { 0, 0, 0 }
};
static const MbItem m_view[] = { { "Vorschau", 0, M_PREVIEW }, { 0, 0, 0 } };
static const MbMenu g_menus[] = { { "Datei", m_file }, { "Bearbeiten", m_edit }, { "Format", m_format }, { "Ansicht", m_view }, { 0, 0 } };

static int menu_state(int cmd)
{
    if (cmd == M_PREVIEW) return g_preview ? MB_CHECK : 0;
    if (g_preview && ((cmd >= M_UNDO && cmd <= M_ALL) || (cmd >= M_H1 && cmd <= M_LINE))) return MB_OFF;
    if (cmd == M_UNDO) return g_ed.at ? 0 : MB_OFF;
    if (cmd == M_REDO) return g_ed.at < g_ed.ops ? 0 : MB_OFF;
    if (cmd == M_CUT || cmd == M_COPY) return g_ed.n ? 0 : MB_OFF;
    if (cmd == M_PASTE) return sys_clip_get(0, 0) > 0 ? 0 : MB_OFF;
    return 0;
}

static int pt_in(int32_t px, int32_t py, int32_t rx, int32_t ry, int32_t rw, int32_t rh)
{
    return px >= rx && px < (rx + rw) && py >= ry && py < (ry + rh);
}

static void load_sample_doc(void)
{
    static const char sample[] =
        "# MariniOS Textverarbeitung\n"
        "\n"
        "Willkommen in **MariniOS Writer**, deinem schlanken Dokumenten-Editor.\n"
        "\n"
        "## Wichtige Funktionen\n"
        "- Formatierung für **Überschriften**, *Kursiv*, Listen und Zitate\n"
        "- Direktes Speichern in /home, auf Platte (/disk) oder USB-Stick (/usb)\n"
        "- Ausgabe als fertige Webseite im Menü Datei\n"
        "\n"
        "> Tipp: Menü Ansicht, Vorschau zeigt den fertigen Text\n"
        "---\n"
        "Viel Spass beim Schreiben auf MariniOS!\n";
    (void)te_set(&g_ed, sample, (int)strlen(sample));
    snprintf(g_status, sizeof(g_status), "Beispieldokument geladen");
}

static int load_doc_file(const char *path)
{
    int rc = ted_load(path);
    if (rc == 0) snprintf(g_doc_path, sizeof(g_doc_path), "%s", path);
    return rc;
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
    const char *hdr = "<!DOCTYPE html>\n<html><head><meta charset=\"utf-8\"><title>MariniOS Dokument</title></head>\n<body>\n";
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
    if (sys_close(fd) != 0) snprintf(g_status, sizeof(g_status), "HTML-Export fehlgeschlagen");
    else snprintf(g_status, sizeof(g_status), "Exportiert nach %s", out_path);
}

static void toggle_line_prefix(const char *pfx)
{
    static const char *const all[4] = { "## ", "# ", "- ", "> " };
    const char *ln = g_lines[g_cur_ln];
    int start = te_line_start(&g_ed, g_ed.cur), off = g_ed.cur - start, old = 0;
    for (int i = 0; i < 4 && !old; ++i)
        if (strncmp(ln, all[i], strlen(all[i])) == 0) old = (int)strlen(all[i]);
    const char *add = old == (int)strlen(pfx) && strncmp(ln, pfx, (size_t)old) == 0 ? "" : pfx; /* same button again: off */
    int m = (int)strlen(add);
    if (!te_replace(&g_ed, start, old, add, m, TE_OTHER)) return;
    te_goto(&g_ed, start + (off > old ? off - old : 0) + m, 0);
}

static void after_edit(void)
{
    ted_sync();
    if (g_ed.full) snprintf(g_status, sizeof(g_status), "Kein Platz mehr");
}

static void save_doc(void) { (void)ted_save_as(g_doc_path, sizeof(g_doc_path), g_doc_path); }

static void dialog_result(int what, const char *path)
{
    if (what == 2) {
        (void)ted_save_as(g_doc_path, sizeof(g_doc_path), path);
    } else if (what == 1 && ted_may_discard(2)) {
        if (load_doc_file(path) == 0) g_dlg = 0;
        after_edit();
    }
}

static void handle_key(uint32_t key)
{
    char path[128];
    if (g_dlg) { int r = ted_dlg_key(key, path, sizeof(path)); if (r) dialog_result(r, path); return; }
    if (key == 27) {
        if (ted_may_discard(3)) g_running = 0;
        return;
    }
    g_ask = 0;
    if (key == KEY_CTRL_S) { save_doc(); return; }
    if (g_preview) {
        if (key == KEY_UP) te_scroll(&g_ed, -1);
        else if (key == KEY_DOWN) te_scroll(&g_ed, 1);
        else if (key == KEY_PGUP) te_scroll(&g_ed, -20);
        else if (key == KEY_PGDN) te_scroll(&g_ed, 20);
        return;
    }
    if (!ted_clip_key(&g_ed, key)) (void)te_key(&g_ed, key);
    after_edit();
}

static void draw_inline_rich(int32_t x, int32_t y, const char *s, uint32_t base_col, int max_chars)
{
    s = ted_latin(s);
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

    /* Paper shadow + sheet */
    uwin_rect(&g_win, PAPER_X + 4, PAPER_Y + 4, PAPER_W, PAPER_H, 0x050912);
    uwin_rect(&g_win, PAPER_X, PAPER_Y, PAPER_W, PAPER_H, COL_PAPER);
    uwin_rect_outline(&g_win, PAPER_X, PAPER_Y, PAPER_W, PAPER_H, 0xCBD5E1);

    if (!g_preview) {
        /* Margin gutter */
        uwin_rect(&g_win, PAPER_X + 1, PAPER_Y + 1, 34, PAPER_H - 2, 0xF1F5F9);
        uwin_rect(&g_win, PAPER_X + 35, PAPER_Y + 1, 1, PAPER_H - 2, COL_PAPER_LN);

        g_ed.rows = VIS_ROWS;
        g_ed.cols = TEXT_COLS;
        if (g_ed.top >= g_line_cnt) g_ed.top = g_line_cnt - 1;
        int pos = te_line_pos(&g_ed, g_ed.top);
        for (int r = 0; r < VIS_ROWS; ++r) {
            int ln = g_ed.top + r;
            if (ln >= g_line_cnt) break;
            int32_t ry = PAPER_Y + 8 + r * ROW_H;

            if (ln == g_cur_ln)
                uwin_rect(&g_win, PAPER_X + 36, ry - 2, PAPER_W - 38, ROW_H, COL_CUR_LN);
            char lnum[8];
            snprintf(lnum, sizeof(lnum), "%3d", ln + 1);
            uwin_text(&g_win, PAPER_X + 6, ry + 3, COL_INK_MUT, 1, lnum);

            const char *txt = g_lines[ln];
            uint32_t col = COL_INK;
            if (strncmp(txt, "# ", 2) == 0) col = COL_BLUE;
            else if (strncmp(txt, "## ", 3) == 0) col = COL_TEAL;
            else if (strncmp(txt, "> ", 2) == 0) col = COL_PURPLE;
            else if (strncmp(txt, "- ", 2) == 0) col = 0x0369A1;

            char vis[256];
            int sa, sb;
            (void)te_view(&g_ed, pos, vis, (int)TEXT_COLS + 1, &sa, &sb);
            if (sb > sa) uwin_rect(&g_win, TEXT_X + sa * 8, ry - 2, (sb - sa) * 8, ROW_H, 0x93C5FD);
            for (int i = 0; vis[i]; ++i) {
                char ch[2] = { vis[i], '\0' };
                uwin_text(&g_win, TEXT_X + i * 8, ry + 3, col, 1, ch);
            }
            if (ln == g_cur_ln) {
                int cpos = te_col_of(&g_ed, g_ed.cur) - g_ed.left;
                if (cpos >= 0 && cpos <= TEXT_COLS)
                    uwin_rect(&g_win, TEXT_X + cpos * 8 - 1, ry, 2, 14, COL_BLUE);
            }
            pos = te_line_end(&g_ed, pos) + 1;
        }
    } else {
        /* Rich formatted reading preview */
        int32_t ry = PAPER_Y + 14;
        for (int i = g_ed.top; i < g_line_cnt && ry < PAPER_Y + PAPER_H - 18; ++i) {
            const char *ln = g_lines[i];
            if (strcmp(ln, "---") == 0) {
                uwin_rect(&g_win, PAPER_X + 24, ry + 6, PAPER_W - 48, 2, 0xCBD5E1);
                ry += 16;
            } else if (strncmp(ln, "# ", 2) == 0) {
                char vis[120];
                int big = (PAPER_W - 48) / 16;
                snprintf(vis, sizeof(vis), "%.*s", big < 119 ? big : 119, ted_latin(ln + 2));
                uwin_text(&g_win, PAPER_X + 24, ry, 0x0F172A, 2, vis);
                uwin_text(&g_win, PAPER_X + 25, ry, 0x0F172A, 2, vis);
                uwin_rect(&g_win, PAPER_X + 24, ry + 19, PAPER_W - 48, 2, COL_ACCENT);
                ry += 28;
            } else if (strncmp(ln, "## ", 3) == 0) {
                uwin_rect(&g_win, PAPER_X + 24, ry, 4, 15, COL_BLUE);
                draw_inline_rich(PAPER_X + 34, ry + 3, ln + 3, COL_BLUE, (PAPER_W - 60) / 8);
                ry += 22;
            } else if (strncmp(ln, "- ", 2) == 0) {
                uwin_circle(&g_win, PAPER_X + 36, ry + 6, 3, COL_TEAL);
                draw_inline_rich(PAPER_X + 48, ry + 2, ln + 2, COL_INK, (PAPER_W - 74) / 8);
                ry += 18;
            } else if (strncmp(ln, "> ", 2) == 0) {
                uwin_rect(&g_win, PAPER_X + 26, ry, 3, 15, COL_PURPLE);
                uwin_rect(&g_win, PAPER_X + 30, ry, PAPER_W - 60, 15, 0xF3E8FF);
                draw_inline_rich(PAPER_X + 38, ry + 3, ln + 2, 0x4C1D95, (PAPER_W - 70) / 8);
                ry += 20;
            } else if (ln[0] == '\0') {
                ry += 12;
            } else {
                draw_inline_rich(PAPER_X + 24, ry + 2, ln, COL_INK, (PAPER_W - 48) / 8);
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
             g_doc_path, te_dirty(&g_ed) ? "*" : "", g_cur_ln + 1, g_line_cnt,
             words, chars, g_status);
    uwin_text(&g_win, 10, WIN_H - 16, 0xCBD5E1, 1, foot);

    um_draw(&g_win);
    ted_dlg_draw(&g_win);

    uwin_flush(&g_win);
}

static void command(int cmd)
{
    static const char *const pfx[4] = { "# ", "## ", "- ", "> " };
    if (cmd != M_NEW && cmd != M_QUIT) g_ask = 0;
    if (cmd == M_NEW) {
        if (ted_may_discard(1)) {
            (void)te_set(&g_ed, "", 0);
            snprintf(g_doc_path, sizeof(g_doc_path), "/home/dokument.md");
            snprintf(g_status, sizeof(g_status), "Neues Dokument");
            g_preview = 0;
        }
    } else if (cmd == M_OPEN || cmd == M_SAVEAS) {
        ted_dlg_open(g_doc_path);
    } else if (cmd == M_SAVE) {
        save_doc();
    } else if (cmd == M_HTML) {
        export_to_html();
    } else if (cmd == M_QUIT) {
        if (ted_may_discard(3)) g_running = 0;
    } else if (cmd == M_PREVIEW) {
        g_preview = !g_preview;
    } else if (cmd >= M_H1 && cmd <= M_QUOTE) {
        toggle_line_prefix(pfx[cmd - M_H1]);
    } else if (cmd == M_BOLD) { /* selected text bold, or a sample */
        int a = te_sel_a(&g_ed), n = te_sel_b(&g_ed) - a;
        char *t = (char *)malloc((size_t)n + 16);
        if (t) {
            if (n) snprintf(t, (size_t)n + 16, "**%.*s**", n, g_ed.b + a); else strcpy(t, "**Fett**");
            (void)te_insert(&g_ed, t, (int)strlen(t));
            free(t);
        }
    } else if (cmd == M_LINE) {
        int a = te_line_start(&g_ed, g_ed.cur), e = te_line_end(&g_ed, g_ed.cur);
        (void)te_replace(&g_ed, a, e - a, "---", 3, TE_OTHER);
    } else if (cmd >= M_UNDO && cmd <= M_ALL) {
        static const uint8_t keys[6] = { 26, 25, 24, 3, 22, 1 };
        handle_key(keys[cmd - M_UNDO]);
    }
    after_edit();
}

static void handle_mouse(int32_t mx, int32_t my)
{
    if (g_dlg) {
        char path[128];
        int r = ted_dlg_click(&g_win, mx, my, path, sizeof(path));
        if (r) dialog_result(r, path);
        return;
    }

    if (!g_preview && pt_in(mx, my, PAPER_X + 36, PAPER_Y + 6, PAPER_W - 40, PAPER_H - 12)) {
        te_mouse_down(&g_ed, (my - (PAPER_Y + 6)) / ROW_H, mx < TEXT_X ? 0 : (mx - TEXT_X + 4) / 8, sys_uptime());
        g_cur_ln = te_line_of(&g_ed, g_ed.cur);
    }
}

int main(int argc, char **argv)
{
    if (uwin_open(&g_win, "MariniOS Writer (Textverarbeitung)", START_W, START_H) < 0) {
        printf("writer: cannot open GUI window\n");
        return 1;
    }

    uwin_all_keys = 1;
    uwin_resizable(&g_win, 480, 260);
    um_init(g_menus, menu_state);
    te_init(&g_ed, TED_MAX);

    if (argc > 1 && argv[1] && argv[1][0]) {
        int rc = load_doc_file(argv[1]);
        if (rc == -1) {
            snprintf(g_doc_path, sizeof(g_doc_path), "%s", argv[1]);
            snprintf(g_status, sizeof(g_status), "Neue Datei");
        }
    } else if (load_doc_file("/home/dokument.md") != 0) {
        load_sample_doc();
    }

    ted_sync();
    render_ui();

    while (g_running) {
        WinEvent ev;
        int dirty = 0;
        while (uwin_poll(&g_win, &ev) == 1) {
            int cmd = g_dlg && ev.type != EV_RESIZE ? MB_NONE : um_event(&g_win, &ev);
            if (cmd > 0) command(cmd);
            if (cmd != MB_NONE) { dirty = 1; continue; }
            if (ev.type == EV_RESIZE) { dirty = 1; continue; }
            if (ev.type == EV_CLOSE) {
                g_running = 0;
                break;
            } else if (ev.type == EV_KEY) {
                handle_key(ev.key);
                dirty = 1;
            } else if (ev.type == EV_WHEEL) {
                if (g_dlg) ted_dlg_wheel(ev.y); else te_scroll(&g_ed, -ev.y * 3);
                dirty = 1;
            } else if (ev.type == EV_MOUSE && ev.btn) {
                handle_mouse(ev.x, ev.y);
                dirty = 1;
            } else if (ev.type == EV_MOVE && g_ed.drag) {
                int32_t dx = ev.x - TEXT_X + 4, dy = ev.y - (PAPER_Y + 6);
                te_mouse_drag(&g_ed, dy < 0 ? -1 : dy / ROW_H, dx < 0 ? (g_ed.left ? -1 : 0) : dx / 8);
                g_cur_ln = te_line_of(&g_ed, g_ed.cur);
                dirty = 1;
            } else if (ev.type == EV_UP) {
                te_mouse_up(&g_ed);
            }
        }
        if (dirty && g_running) render_ui();
        sys_sleep(20);
    }

    uwin_destroy(&g_win);
    return 0;
}
