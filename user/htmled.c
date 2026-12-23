#include "ted.h"
#include "umenu.h"

#define START_W     784
#define START_H     524
#define WIN_W       (g_win.w)
#define WIN_H       (g_win.h)
#define BODY_Y      30
#define BODY_H      (WIN_H - BODY_Y - 28)
#define CODE_W      (g_view_mode == 0 ? (WIN_W - 24) / 2 : WIN_W - 16) /* half of the window in split view */
#define VIS_ROWS    ((BODY_H - 12) / ROW_H)
#define ROW_H       18

#define COL_BG      0x0B1220
#define COL_TOPBAR  0x131F36
#define COL_BORDER  0x2A3F5F
#define COL_CODE_BG 0x09111E
#define COL_GUTTER  0x0E1A2E
#define COL_CUR_LN  0x132642
#define COL_TEXT    0xE2E8F0
#define COL_MUTED   0x64748B
#define COL_TAG     0x38BDF8
#define COL_STR     0xFBBF24
#define COL_COMM    0x4ADE80

static UWindow g_win;
static int  g_view_mode = 0; /* 0 = Split, 1 = Code only, 2 = Preview only */
static char g_path[128] = "/home/page.html";
static int  g_running = 1;

enum { M_NEW = 1, M_OPEN, M_SAVE, M_SAVEAS, M_TPL1, M_TPL2, M_QUIT, M_UNDO, M_REDO, M_CUT, M_COPY, M_PASTE, M_ALL,
       M_H1, M_P, M_BTN, M_LINK, M_LIST, M_HR, M_SPLIT, M_CODE, M_PREVIEW };
static const MbItem m_file[] = {
    { "Neu", 0, M_NEW }, { "Öffnen ...", 0, M_OPEN }, { "Speichern", "Strg+S", M_SAVE }, { "Speichern unter ...", 0, M_SAVEAS }, { "-", 0, 0 },
    { "Vorlage: Seite", 0, M_TPL1 }, { "Vorlage: Visitenkarte", 0, M_TPL2 }, { "-", 0, 0 }, { "Beenden", "Esc", M_QUIT }, { 0, 0, 0 }
};
static const MbItem m_edit[] = {
    { "Rückgängig", "Strg+Z", M_UNDO }, { "Wiederholen", "Strg+Y", M_REDO }, { "-", 0, 0 },
    { "Ausschneiden", "Strg+X", M_CUT }, { "Kopieren", "Strg+C", M_COPY }, { "Einfügen", "Strg+V", M_PASTE }, { "-", 0, 0 },
    { "Alles markieren", "Strg+A", M_ALL }, { 0, 0, 0 }
};
static const MbItem m_insert[] = {
    { "Überschrift", "h1", M_H1 }, { "Absatz", "p", M_P }, { "Schaltfläche", "button", M_BTN }, { "Link", "a", M_LINK },
    { "Liste", "ul", M_LIST }, { "Trennlinie", "hr", M_HR }, { 0, 0, 0 }
};
static const MbItem m_view[] = { { "Code und Vorschau", 0, M_SPLIT }, { "Nur Code", 0, M_CODE }, { "Nur Vorschau", 0, M_PREVIEW }, { 0, 0, 0 } };
static const MbMenu g_menus[] = { { "Datei", m_file }, { "Bearbeiten", m_edit }, { "Element", m_insert }, { "Ansicht", m_view }, { 0, 0 } };

static int menu_state(int cmd)
{
    if (cmd >= M_SPLIT) return g_view_mode == cmd - M_SPLIT ? MB_CHECK : 0;
    if (g_view_mode == 2 && cmd >= M_UNDO && cmd <= M_HR) return MB_OFF;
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

static char to_lower_ch(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

static int ci_starts(const char *s, const char *lit)
{
    while (*lit) {
        if (to_lower_ch(*s) != to_lower_ch(*lit)) return 0;
        s++; lit++;
    }
    return 1;
}

static void load_template(int kind)
{
    static const char tmpl0[] =
        "<!DOCTYPE html>\n"
        "<html>\n"
        "<head><title>Meine MariniOS Seite</title></head>\n"
        "<body>\n"
        "  <h1>Hallo aus MariniOS HTML Studio!</h1>\n"
        "  <p>Bearbeite links den <b>HTML-Code</b> und sieh rechts\n"
        "     sofort die <i>Live-Vorschau</i>.</p>\n"
        "  <hr>\n"
        "  <h2>Features</h2>\n"
        "  <ul>\n"
        "    <li>Syntax-Highlighting für Tags &amp; Strings</li>\n"
        "    <li>Bausteine im Menü Element</li>\n"
        "    <li>Speichern auf /home oder /disk</li>\n"
        "  </ul>\n"
        "  <p><a href=\"file:///home/welcome.html\">Zur Startseite</a></p>\n"
        "  <button>Klick Mich</button>\n"
        "</body>\n"
        "</html>\n";
    static const char tmpl1[] =
        "<!DOCTYPE html>\n"
        "<html>\n"
        "<head><title>Visitenkarte</title></head>\n"
        "<body>\n"
        "  <h1>MariniOS Developer Card</h1>\n"
        "  <p>System: <b>MariniOS x86-64</b> mit <code>Prism Glass</code></p>\n"
        "  <hr>\n"
        "  <h3>Projekte</h3>\n"
        "  <ul>\n"
        "    <li>Eigener Kernel &amp; TLS 1.2 Stack</li>\n"
        "    <li>Python 3 &amp; Retro-Games</li>\n"
        "  </ul>\n"
        "  <button>Kontakt aufnehmen</button>\n"
        "</body>\n"
        "</html>\n";
    const char *src = (kind % 2 == 0) ? tmpl0 : tmpl1;
    te_goto(&g_ed, 0, 0);
    g_ed.anc = g_ed.n;
    (void)te_insert(&g_ed, src, (int)strlen(src)); /* one step, Undo brings the old text back */
    te_goto(&g_ed, 0, 0);
    te_show(&g_ed);
    snprintf(g_status, sizeof(g_status), "HTML-Vorlage geladen (Undo = zurück)");
}

static int load_html_file(const char *path)
{
    int rc = ted_load(path);
    if (rc == 0) snprintf(g_path, sizeof(g_path), "%s", path);
    return rc;
}

static void insert_snippet_line(const char *snippet)
{
    char t[160];
    int a = te_line_start(&g_ed, g_ed.cur), e = te_line_end(&g_ed, g_ed.cur);
    snprintf(t, sizeof(t), a == e ? "%s" : "\n%s", snippet);
    te_goto(&g_ed, e, 0);
    (void)te_insert(&g_ed, t, (int)strlen(t));
    te_show(&g_ed);
}

static void after_edit(void)
{
    ted_sync();
    if (g_ed.full) snprintf(g_status, sizeof(g_status), "Kein Platz mehr");
}

static void save_page(void) { (void)ted_save_as(g_path, sizeof(g_path), g_path); }

static void dialog_result(int what, const char *path)
{
    if (what == 2) {
        (void)ted_save_as(g_path, sizeof(g_path), path);
    } else if (what == 1 && ted_may_discard(2)) {
        if (load_html_file(path) == 0) g_dlg = 0;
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
    if (key == KEY_CTRL_S) { save_page(); return; }
    if (g_view_mode == 2) {
        if (key == KEY_UP) te_scroll(&g_ed, -1);
        else if (key == KEY_DOWN) te_scroll(&g_ed, 1);
        return;
    }
    if (!ted_clip_key(&g_ed, key)) (void)te_key(&g_ed, key);
    after_edit();
}

static void draw_html_code_line(int32_t x, int32_t y, const char *s, int max_cols)
{
    int col = 0;
    int in_tag = 0;
    int in_str = 0;
    int in_comm = 0;
    for (int i = 0; s[i] && col < max_cols; ++i) {
        if (!in_comm && s[i] == '<' && strncmp(s + i, "<!--", 4) == 0) in_comm = 1;
        if (in_comm) {
            char ch[2] = { s[i], '\0' };
            uwin_text(&g_win, x, y, COL_COMM, 1, ch);
            if (i >= 2 && s[i - 2] == '-' && s[i - 1] == '-' && s[i] == '>') in_comm = 0;
            x += 8; col++;
            continue;
        }
        if (s[i] == '<') in_tag = 1;
        uint32_t fg = COL_TEXT;
        if (in_tag) {
            if (s[i] == '"') {
                fg = COL_STR;
                in_str = !in_str;
            } else {
                fg = in_str ? COL_STR : COL_TAG;
            }
        }
        char ch[2] = { s[i], '\0' };
        uwin_text(&g_win, x, y, fg, 1, ch);
        if (s[i] == '>') { in_tag = 0; in_str = 0; }
        x += 8; col++;
    }
}

/* Assemble full HTML buffer for live preview */
static size_t collect_html(char *out, size_t cap)
{
    size_t pos = 0;
    for (int i = 0; i < g_line_cnt && pos + 2 < cap; ++i) {
        size_t l = strlen(g_lines[i]);
        const char *ln = ted_latin(g_lines[i]);
        if (l > 511) { /* very long line: raw, only for the preview */ ln = g_lines[i]; } else l = strlen(ln);
        if (pos + l + 2 >= cap) l = cap - pos - 2;
        memcpy(out + pos, ln, l);
        pos += l;
        out[pos++] = '\n';
    }
    out[pos] = '\0';
    return pos;
}

static void render_html_preview(int32_t px, int32_t py, int32_t pw, int32_t ph)
{
    /* Browser chrome frame */
    uwin_rect(&g_win, px, py, pw, ph, 0xFFFFFF);
    uwin_rect_outline(&g_win, px, py, pw, ph, COL_BORDER);
    uwin_rect(&g_win, px, py, pw, 26, 0xE2E8F0);
    uwin_rect(&g_win, px, py + 26, pw, 1, 0xCBD5E1);

    /* Traffic lights + parsed title */
    uwin_circle(&g_win, px + 14, py + 13, 4, 0xEF4444);
    uwin_circle(&g_win, px + 26, py + 13, 4, 0xF59E0B);
    uwin_circle(&g_win, px + 38, py + 13, 4, 0x22C55E);

    static char full[65536];
    collect_html(full, sizeof(full));

    char title[48] = "Live Preview";
    for (const char *p = full; *p; ++p) {
        if (ci_starts(p, "<title>")) {
            p += 7;
            int k = 0;
            while (*p && !ci_starts(p, "</title>") && k + 1 < (int)sizeof(title)) {
                if (*p != '\n' && *p != '\r') title[k++] = *p;
                p++;
            }
            title[k] = '\0';
            break;
        }
    }
    uwin_text(&g_win, px + 52, py + 9, 0x334155, 1, title);

    /* Render body content */
    int32_t left = px + 14;
    int32_t right = px + pw - 14;
    int32_t cx = left;
    int32_t cy = py + 36;
    int32_t bottom = py + ph - 12;

    int in_h = 0, bold = 0, ital = 0, in_code = 0, in_link = 0, in_btn = 0, skip = 0;
    int last_space = 1;
    char btn_buf[48];
    int btn_len = 0;

    const char *p = full;
    while (*p && cy < bottom) {
        if (*p == '<') {
            if (strncmp(p, "<!--", 4) == 0) {
                const char *e = strstr(p + 4, "-->");
                p = e ? (e + 3) : (p + strlen(p));
                continue;
            }
            char tag[64];
            int ti = 0;
            p++;
            while (*p && *p != '>') {
                if (ti + 1 < (int)sizeof(tag)) {
                    tag[ti++] = to_lower_ch(*p);
                }
                p++;
            }
            tag[ti] = '\0';
            if (*p == '>') p++;

            /* Extract tag name */
            char tname[16];
            int ni = 0;
            while (tag[ni] && tag[ni] != ' ' && ni + 1 < (int)sizeof(tname)) {
                tname[ni] = tag[ni];
                ni++;
            }
            tname[ni] = '\0';

            if (strcmp(tname, "head") == 0 || strcmp(tname, "style") == 0 || strcmp(tname, "script") == 0) {
                skip = 1;
            } else if (strcmp(tname, "/head") == 0 || strcmp(tname, "/style") == 0 || strcmp(tname, "/script") == 0) {
                skip = 0;
            } else if (skip) {
                continue;
            } else if (strcmp(tname, "h1") == 0) {
                if (cx > left) cy += 18;
                in_h = 1; cx = left; last_space = 1;
            } else if (strcmp(tname, "/h1") == 0) {
                uwin_rect(&g_win, left, cy + 19, pw - 28, 2, 0x38BDF8);
                in_h = 0; cy += 26; cx = left; last_space = 1;
            } else if (strcmp(tname, "h2") == 0 || strcmp(tname, "h3") == 0) {
                if (cx > left) cy += 16;
                in_h = (tname[1] == '2') ? 2 : 3; cx = left; last_space = 1;
            } else if (strcmp(tname, "/h2") == 0 || strcmp(tname, "/h3") == 0) {
                in_h = 0; cy += 20; cx = left; last_space = 1;
            } else if (strcmp(tname, "p") == 0 || strcmp(tname, "/p") == 0 || strcmp(tname, "br") == 0 || strcmp(tname, "div") == 0 || strcmp(tname, "/div") == 0) {
                if (cx > left) cy += 16;
                else if (strcmp(tname, "br") == 0) cy += 14;
                cx = left; last_space = 1;
            } else if (strcmp(tname, "hr") == 0) {
                if (cx > left) cy += 14;
                uwin_rect(&g_win, left, cy + 4, pw - 28, 2, 0xCBD5E1);
                cy += 14; cx = left; last_space = 1;
            } else if (strcmp(tname, "li") == 0) {
                if (cx > left) cy += 16;
                uwin_circle(&g_win, left + 8, cy + 4, 3, 0x0284C7);
                cx = left + 18; last_space = 1;
            } else if (strcmp(tname, "/li") == 0) {
                cy += 16; cx = left; last_space = 1;
            } else if (strcmp(tname, "b") == 0 || strcmp(tname, "strong") == 0) bold = 1;
            else if (strcmp(tname, "/b") == 0 || strcmp(tname, "/strong") == 0) bold = 0;
            else if (strcmp(tname, "i") == 0 || strcmp(tname, "em") == 0) ital = 1;
            else if (strcmp(tname, "/i") == 0 || strcmp(tname, "/em") == 0) ital = 0;
            else if (strcmp(tname, "code") == 0) in_code = 1;
            else if (strcmp(tname, "/code") == 0) in_code = 0;
            else if (strcmp(tname, "a") == 0) in_link = 1;
            else if (strcmp(tname, "/a") == 0) in_link = 0;
            else if (strcmp(tname, "button") == 0) { in_btn = 1; btn_len = 0; }
            else if (strcmp(tname, "/button") == 0) {
                btn_buf[btn_len] = '\0';
                if (cx > left) cy += 18;
                int32_t bw = btn_len * 8 + 20;
                if (bw < 60) bw = 60;
                uwin_rect(&g_win, left, cy, bw, 22, 0x2563EB);
                uwin_rect_outline(&g_win, left, cy, bw, 22, 0x1D4ED8);
                uwin_text(&g_win, left + 10, cy + 7, 0xFFFFFF, 1, btn_buf);
                cy += 28; cx = left; in_btn = 0; last_space = 1;
            }
            continue;
        }

        if (skip) { p++; continue; }

        char ch = *p++;
        if (ch == '&') {
            if (strncmp(p, "amp;", 4) == 0) { ch = '&'; p += 4; }
            else if (strncmp(p, "lt;", 3) == 0) { ch = '<'; p += 3; }
            else if (strncmp(p, "gt;", 3) == 0) { ch = '>'; p += 3; }
            else if (strncmp(p, "quot;", 5) == 0) { ch = '"'; p += 5; }
            else if (strncmp(p, "nbsp;", 5) == 0) { ch = ' '; p += 5; }
        }
        if (ch == '\n' || ch == '\r' || ch == '\t') ch = ' ';

        if (in_btn) {
            if (btn_len + 1 < (int)sizeof(btn_buf)) btn_buf[btn_len++] = ch;
            continue;
        }
        if (ch == ' ') {
            if (last_space) continue;
            last_space = 1;
        } else {
            last_space = 0;
        }

        uint32_t sc = (in_h == 1) ? 2u : 1u;
        int32_t adv = 8 * (int32_t)sc;
        if (cx + adv > right) {
            cy += (in_h == 1) ? 20 : 15;
            cx = left;
            if (ch == ' ') continue;
        }
        if (cy >= bottom) break;

        uint32_t fg = 0x0F172A;
        if (in_h == 1) fg = 0x0F172A;
        else if (in_h == 2) fg = 0x1D4ED8;
        else if (in_h == 3) fg = 0x0F766E;
        else if (in_link) fg = 0x2563EB;
        else if (in_code) { uwin_rect(&g_win, cx, cy - 1, adv, 11, 0xE2E8F0); fg = 0xBE123C; }
        else if (bold) fg = 0x1E3A8A;
        else if (ital) fg = 0x6D28D9;

        char s[2] = { ch, '\0' };
        uwin_text(&g_win, cx, cy, fg, sc, s);
        if (bold || in_h > 0) uwin_text(&g_win, cx + 1, cy, fg, sc, s);
        if (in_link) uwin_rect(&g_win, cx, cy + 9, adv, 1, 0x2563EB);
        cx += adv;
    }
}

static void render_ui(void)
{
    uwin_clear(&g_win, COL_BG);

    int32_t body_y = BODY_Y;
    int32_t body_h = BODY_H;

    if (g_view_mode != 2) {
        int32_t cx = 8;
        int32_t cw = CODE_W;
        uwin_rect(&g_win, cx, body_y, cw, body_h, COL_CODE_BG);
        uwin_rect_outline(&g_win, cx, body_y, cw, body_h, COL_TAG);
        uwin_rect(&g_win, cx + 1, body_y + 1, 30, body_h - 2, COL_GUTTER);

        int max_cols = (cw - 40) / 8;
        if (max_cols > 200) max_cols = 200;
        g_ed.rows = VIS_ROWS;
        g_ed.cols = max_cols;
        if (g_ed.top >= g_line_cnt) g_ed.top = g_line_cnt - 1;
        int pos = te_line_pos(&g_ed, g_ed.top);
        for (int r = 0; r < VIS_ROWS; ++r) {
            int ln = g_ed.top + r;
            if (ln >= g_line_cnt) break;
            int32_t ry = body_y + 8 + r * ROW_H;
            if (ln == g_cur_ln)
                uwin_rect(&g_win, cx + 32, ry - 2, cw - 34, ROW_H, COL_CUR_LN);
            char lnum[6];
            snprintf(lnum, sizeof(lnum), "%3d", ln + 1);
            uwin_text(&g_win, cx + 3, ry + 3, COL_MUTED, 1, lnum);
            char vis[204];
            int sa, sb;
            (void)te_view(&g_ed, pos, vis, sizeof(vis), &sa, &sb);
            if (sb > sa) uwin_rect(&g_win, cx + 36 + sa * 8, ry - 2, (sb - sa) * 8, ROW_H, 0x1E4A8A);
            draw_html_code_line(cx + 36, ry + 3, vis, max_cols);
            if (ln == g_cur_ln) {
                int cpos = te_col_of(&g_ed, g_ed.cur) - g_ed.left;
                if (cpos >= 0 && cpos <= max_cols)
                    uwin_rect(&g_win, cx + 36 + cpos * 8 - 1, ry, 2, 14, 0xFFFFFF);
            }
            pos = te_line_end(&g_ed, pos) + 1;
        }
    }

    if (g_view_mode != 1) {
        int32_t px = (g_view_mode == 0) ? CODE_W + 16 : 8;
        int32_t pw = WIN_W - 8 - px;
        render_html_preview(px, body_y, pw, body_h);
    }

    /* Footer */
    uwin_rect(&g_win, 0, WIN_H - 24, WIN_W, 24, COL_TOPBAR);
    uwin_rect(&g_win, 0, WIN_H - 24, WIN_W, 1, COL_BORDER);
    char foot[128];
    snprintf(foot, sizeof(foot), "%s%s | Z:%d/%d | %s | Esc beendet",
             g_path, te_dirty(&g_ed) ? "*" : "", g_cur_ln + 1, g_line_cnt, g_status);
    uwin_text(&g_win, 10, WIN_H - 16, 0xCBD5E1, 1, foot);

    um_draw(&g_win);
    ted_dlg_draw(&g_win);

    uwin_flush(&g_win);
}

static void command(int cmd)
{
    static const char *const parts[6] = {
        "  <h1>Neue Überschrift</h1>", "  <p>Neuer Absatz mit <b>Text</b>.</p>", "  <button>Aktion</button>",
        "  <p><a href=\"file:///home/welcome.html\">Link</a></p>", "  <ul><li>Punkt 1</li><li>Punkt 2</li></ul>", "  <hr>"
    };
    if (cmd != M_NEW && cmd != M_QUIT) g_ask = 0;
    if (cmd == M_NEW) {
        if (ted_may_discard(1)) {
            static const char fresh[] = "<!DOCTYPE html>\n<html><head><meta charset=\"utf-8\"></head><body>\n<h1>Titel</h1>\n<p>Text</p>\n</body></html>\n";
            (void)te_set(&g_ed, fresh, (int)sizeof(fresh) - 1);
            snprintf(g_path, sizeof(g_path), "/home/page.html");
            snprintf(g_status, sizeof(g_status), "Neues HTML-Dokument");
        }
    } else if (cmd == M_OPEN || cmd == M_SAVEAS) {
        ted_dlg_open(g_path);
    } else if (cmd == M_SAVE) {
        save_page();
    } else if (cmd == M_TPL1 || cmd == M_TPL2) {
        load_template(cmd - M_TPL1);
    } else if (cmd == M_QUIT) {
        if (ted_may_discard(3)) g_running = 0;
    } else if (cmd >= M_H1 && cmd <= M_HR) {
        insert_snippet_line(parts[cmd - M_H1]);
    } else if (cmd >= M_SPLIT) {
        g_view_mode = cmd - M_SPLIT;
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

    if (g_view_mode != 2) {
        int32_t cw = CODE_W;
        if (pt_in(mx, my, 40, BODY_Y + 2, cw - 34, BODY_H - 4)) {
            te_mouse_down(&g_ed, (my - BODY_Y - 6) < 0 ? 0 : (my - BODY_Y - 6) / ROW_H, mx < 44 ? 0 : (mx - 44 + 4) / 8, sys_uptime());
            g_cur_ln = te_line_of(&g_ed, g_ed.cur);
        }
    }
}

int main(int argc, char **argv)
{
    if (uwin_open(&g_win, "MariniOS HTML Studio", START_W, START_H) < 0) {
        printf("htmled: cannot open GUI window\n");
        return 1;
    }

    uwin_all_keys = 1;
    uwin_resizable(&g_win, 480, 260);
    um_init(g_menus, menu_state);
    te_init(&g_ed, TED_MAX);
    g_ed.indent = 1;

    if (argc > 1 && argv[1] && argv[1][0]) {
        if (load_html_file(argv[1]) != 0) {
            load_template(0);
            snprintf(g_path, sizeof(g_path), "%s", argv[1]);
        }
    } else if (load_html_file("/home/page.html") != 0) {
        load_template(0);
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
                int32_t dx = ev.x - 44 + 4, dy = ev.y - BODY_Y - 6;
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
