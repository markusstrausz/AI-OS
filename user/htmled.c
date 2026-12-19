#include "libc.h"

#define WIN_W       780
#define WIN_H       520
#define MAX_LINES   180
#define LINE_CAP    104
#define VIS_ROWS    24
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
static char g_lines[MAX_LINES][LINE_CAP];
static int  g_line_cnt = 1;
static int  g_cur_ln = 0;
static int  g_cur_col = 0;
static int  g_scroll = 0;
static int  g_view_mode = 0; /* 0 = Split, 1 = Code only, 2 = Preview only */
static int  g_dirty = 0;
static char g_path[128] = "/home/page.html";
static char g_status[80] = "Live-Vorschau aktiv";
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
    {   6, 8, 36, 24, "Neu",       0x64748B },
    {  45, 8, 46, 24, "Laden",     0x38BDF8 },
    {  94, 8, 76, 24, "Speichern", 0x34D399 },
    { 174, 8, 32, 24, "+H1",       0x60A5FA },
    { 209, 8, 28, 24, "+P",        0x60A5FA },
    { 240, 8, 42, 24, "+Btn",      0xF472B6 },
    { 285, 8, 46, 24, "+Link",     0x2DD4BF },
    { 334, 8, 46, 24, "+List",     0xA78BFA },
    { 383, 8, 32, 24, "+HR",       0x94A3B8 },
    { 419, 8, 34, 24, "Kop",       0x38BDF8 },
    { 456, 8, 40, 24, "Einf",      0xFBBF24 },
    { 500, 8, 66, 24, "Ansicht",   0x38BDF8 },
    { 570, 8, 68, 24, "Vorlage",   0xFBBF24 },
    { 642, 8, 62, 24, "Hoch",      0x475569 },
    { 708, 8, 64, 24, "Runter",    0x475569 }
};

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

static void clear_doc(void)
{
    memset(g_lines, 0, sizeof(g_lines));
    g_line_cnt = 1;
    g_cur_ln = 0;
    g_cur_col = 0;
    g_scroll = 0;
}

static void load_text(const char *txt, size_t len)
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
            if (col + 1 < LINE_CAP) g_lines[ln][col++] = c;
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
        "    <li>Syntax-Highlighting fuer Tags &amp; Strings</li>\n"
        "    <li>Snippet-Buttons (+H1, +P, +Btn, +Link)</li>\n"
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
    load_text(src, strlen(src));
    snprintf(g_status, sizeof(g_status), "HTML-Vorlage geladen");
}

static int load_html_file(const char *path)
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
    strncpy(g_path, path, sizeof(g_path) - 1);
    g_path[sizeof(g_path) - 1] = '\0';
    load_text(buf, tot);
    free(buf);
    snprintf(g_status, sizeof(g_status), "Geladen: %s (%u B)", g_path, (unsigned)tot);
    return 0;
}

static int save_html_file(const char *path)
{
    int fd = sys_open(path, O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0) {
        snprintf(g_status, sizeof(g_status), "Speicherfehler: %s", path);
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

static void cycle_open_html(void)
{
    static const char *cands[4] = {
        "/home/page.html", "/home/welcome.html", "/home/dokument.html", "/disk/page.html"
    };
    static int idx = 0;
    for (int t = 0; t < 4; ++t) {
        idx = (idx + 1) % 4;
        if (load_html_file(cands[idx]) == 0) return;
    }
    load_template(0);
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

static void insert_snippet_line(const char *snippet)
{
    if (g_line_cnt >= MAX_LINES) return;
    int dst = g_cur_ln + 1;
    if (g_lines[g_cur_ln][0] == '\0') {
        snprintf(g_lines[g_cur_ln], LINE_CAP, "%s", snippet);
        g_cur_col = (int)strlen(g_lines[g_cur_ln]);
    } else {
        for (int i = g_line_cnt; i > dst; --i) {
            memcpy(g_lines[i], g_lines[i - 1], LINE_CAP);
        }
        g_line_cnt++;
        snprintf(g_lines[dst], LINE_CAP, "%s", snippet);
        g_cur_ln = dst;
        g_cur_col = (int)strlen(g_lines[dst]);
    }
    g_dirty = 1;
    ensure_cursor_visible();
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
    if (key == 27) { g_running = 0; return; }
    if (key == 3 || key == 24) {
        copy_cur_line(key == 24);
        return;
    }
    if (key == 22 && g_view_mode != 2) {
        paste_from_clip();
        return;
    }
    if (key == KEY_UP) {
        if (g_view_mode == 2) { if (g_scroll > 0) g_scroll--; return; }
        if (g_cur_ln > 0) g_cur_ln--;
        ensure_cursor_visible();
        return;
    }
    if (key == KEY_DOWN) {
        if (g_view_mode == 2) { if (g_scroll + 1 < g_line_cnt) g_scroll++; return; }
        if (g_cur_ln + 1 < g_line_cnt) g_cur_ln++;
        ensure_cursor_visible();
        return;
    }
    if (g_view_mode == 2) return;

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
        if (pos + l + 2 >= cap) l = cap - pos - 2;
        memcpy(out + pos, g_lines[i], l);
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

    static char full[20480];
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

    /* Toolbar */
    uwin_rect(&g_win, 0, 0, WIN_W, 38, COL_TOPBAR);
    uwin_rect(&g_win, 0, 38, WIN_W, 1, COL_BORDER);
    for (int i = 0; i < 15; ++i) {
        const char *lbl = g_btns[i].label;
        if (i == 11) {
            lbl = (g_view_mode == 0) ? "Split" : (g_view_mode == 1 ? "Code" : "Preview");
        }
        uwin_rect(&g_win, g_btns[i].x, g_btns[i].y, g_btns[i].w, g_btns[i].h, 0x1E293B);
        uwin_rect_outline(&g_win, g_btns[i].x, g_btns[i].y, g_btns[i].w, g_btns[i].h, g_btns[i].accent);
        int tw = (int)strlen(lbl) * 8;
        int tx = g_btns[i].x + (g_btns[i].w - tw) / 2;
        if (tx < g_btns[i].x + 2) tx = g_btns[i].x + 2;
        uwin_text(&g_win, tx, g_btns[i].y + 8, 0xF1F5F9, 1, lbl);
    }

    int32_t body_y = 44;
    int32_t body_h = WIN_H - 72;

    if (g_view_mode != 2) {
        int32_t cx = 8;
        int32_t cw = (g_view_mode == 0) ? 380 : (WIN_W - 16);
        uwin_rect(&g_win, cx, body_y, cw, body_h, COL_CODE_BG);
        uwin_rect_outline(&g_win, cx, body_y, cw, body_h, COL_TAG);
        uwin_rect(&g_win, cx + 1, body_y + 1, 30, body_h - 2, COL_GUTTER);

        int max_cols = (cw - 40) / 8;
        for (int r = 0; r < VIS_ROWS; ++r) {
            int ln = g_scroll + r;
            if (ln >= g_line_cnt) break;
            int32_t ry = body_y + 8 + r * ROW_H;
            if (ln == g_cur_ln) {
                uwin_rect(&g_win, cx + 32, ry - 2, cw - 34, ROW_H, COL_CUR_LN);
            }
            char lnum[6];
            snprintf(lnum, sizeof(lnum), "%3d", ln + 1);
            uwin_text(&g_win, cx + 3, ry + 3, COL_MUTED, 1, lnum);
            draw_html_code_line(cx + 36, ry + 3, g_lines[ln], max_cols);

            if (ln == g_cur_ln) {
                int cpos = g_cur_col;
                if (cpos > max_cols) cpos = max_cols;
                uwin_rect(&g_win, cx + 36 + cpos * 8, ry + 1, 2, 13, COL_TAG);
            }
        }
    }

    if (g_view_mode != 1) {
        int32_t px = (g_view_mode == 0) ? 396 : 8;
        int32_t pw = (g_view_mode == 0) ? (WIN_W - 404) : (WIN_W - 16);
        render_html_preview(px, body_y, pw, body_h);
    }

    /* Footer */
    uwin_rect(&g_win, 0, WIN_H - 24, WIN_W, 24, COL_TOPBAR);
    uwin_rect(&g_win, 0, WIN_H - 24, WIN_W, 1, COL_BORDER);
    char foot[128];
    snprintf(foot, sizeof(foot), "%s%s | Z:%d/%d | %s | ESC: Exit",
             g_path, g_dirty ? "*" : "", g_cur_ln + 1, g_line_cnt, g_status);
    foot[95] = '\0';
    uwin_text(&g_win, 10, WIN_H - 16, 0xCBD5E1, 1, foot);

    if (g_picker) {
        int32_t px = 170, py = 74, pw = 440, ph = 370;
        uwin_rect(&g_win, px + 4, py + 4, pw, ph, 0x020617);
        uwin_rect(&g_win, px, py, pw, ph, 0x131F36);
        uwin_rect_outline(&g_win, px, py, pw, ph, 0x38BDF8);
        uwin_text(&g_win, px + 14, py + 12, 0x38BDF8, 1, "HTML/Datei waehlen oder auf /disk sichern");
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
        uwin_text(&g_win, px + 32, py + ph - 26, 0xFFFFFF, 1, "Save /disk/page.html");
        uwin_rect(&g_win, px + 224, py + ph - 34, 140, 24, 0x1E293B);
        uwin_rect_outline(&g_win, px + 224, py + ph - 34, 140, 24, 0x64748B);
        uwin_text(&g_win, px + 252, py + ph - 26, 0xE2E8F0, 1, "Abbrechen");
    }

    uwin_flush(&g_win);
}

static void handle_mouse(int32_t mx, int32_t my)
{
    static int tmpl_idx = 0;
    if (g_picker) {
        int32_t px = 170, py = 74, pw = 440, ph = 370;
        if (pt_in(mx, my, px + pw - 28, py + 8, 20, 18) || pt_in(mx, my, px + 224, py + ph - 34, 140, 24)) {
            g_picker = 0; return;
        }
        if (pt_in(mx, my, px + 12, py + ph - 34, 200, 24)) {
            strncpy(g_path, "/disk/page.html", sizeof(g_path) - 1);
            save_html_file(g_path);
            g_picker = 0; return;
        }
        for (int i = 0; i < g_pick_cnt && i < 12; ++i) {
            if (pt_in(mx, my, px + 12, py + 38 + i * 24, pw - 24, 21)) {
                load_html_file(g_pick_paths[i]);
                g_picker = 0; return;
            }
        }
        return;
    }

    for (int i = 0; i < 15; ++i) {
        if (pt_in(mx, my, g_btns[i].x, g_btns[i].y, g_btns[i].w, g_btns[i].h)) {
            if (i == 0) {
                clear_doc();
                snprintf(g_lines[0], LINE_CAP, "<!DOCTYPE html>");
                snprintf(g_lines[1], LINE_CAP, "<html><body><h1>Titel</h1><p>Text</p></body></html>");
                g_line_cnt = 2;
                g_dirty = 1;
                snprintf(g_status, sizeof(g_status), "Neues HTML-Dokument");
            } else if (i == 1) {
                scan_picker_files();
                if (g_pick_cnt > 0) g_picker = 1;
                else cycle_open_html();
            } else if (i == 2) {
                save_html_file(g_path);
            } else if (i == 3) {
                insert_snippet_line("  <h1>Neue Ueberschrift</h1>");
            } else if (i == 4) {
                insert_snippet_line("  <p>Neuer Absatz mit <b>Text</b>.</p>");
            } else if (i == 5) {
                insert_snippet_line("  <button>Aktion</button>");
            } else if (i == 6) {
                insert_snippet_line("  <p><a href=\"file:///home/welcome.html\">Link</a></p>");
            } else if (i == 7) {
                insert_snippet_line("  <ul><li>Punkt 1</li><li>Punkt 2</li></ul>");
            } else if (i == 8) {
                insert_snippet_line("  <hr>");
            } else if (i == 9) {
                copy_cur_line(0);
            } else if (i == 10) {
                if (g_view_mode != 2) paste_from_clip();
            } else if (i == 11) {
                g_view_mode = (g_view_mode + 1) % 3;
            } else if (i == 12) {
                tmpl_idx++;
                load_template(tmpl_idx);
            } else if (i == 13) {
                if (g_scroll > 0) g_scroll--;
            } else if (i == 14) {
                if (g_scroll + 1 < g_line_cnt) g_scroll++;
            }
            return;
        }
    }

    if (g_view_mode != 2) {
        int32_t cw = (g_view_mode == 0) ? 380 : (WIN_W - 16);
        if (pt_in(mx, my, 40, 46, cw - 34, WIN_H - 76)) {
            int r = (my - 52) / ROW_H;
            int ln = g_scroll + r;
            if (ln >= g_line_cnt) ln = g_line_cnt - 1;
            if (ln < 0) ln = 0;
            g_cur_ln = ln;
            int col = (mx - 44 + 4) / 8;
            int len = (int)strlen(g_lines[ln]);
            if (col < 0) col = 0;
            if (col > len) col = len;
            g_cur_col = col;
        }
    }
}

int main(int argc, char **argv)
{
    if (uwin_open(&g_win, "MariniOS HTML Studio", WIN_W, WIN_H) < 0) {
        printf("htmled: cannot open GUI window\n");
        return 1;
    }

    if (argc > 1 && argv[1] && argv[1][0]) {
        if (load_html_file(argv[1]) != 0) {
            load_template(0);
            strncpy(g_path, argv[1], sizeof(g_path) - 1);
        }
    } else if (load_html_file("/home/page.html") != 0) {
        load_template(0);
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
