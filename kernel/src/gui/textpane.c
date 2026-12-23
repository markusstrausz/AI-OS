#include "gui/textpane.h"

#include "dev/clip.h"
#include "drivers/fb.h"
#include "drivers/timer.h"

#define ROW_H   18
#define COL_W   8
#define BAR_W   10
#define VIEW_MAX 512

#define C_BG     0x09111E
#define C_GUTTER 0x0E1A2E
#define C_SEL    0x1E4A8A
#define C_TEXT   0xE2E8F0
#define C_MUTED  0x64748B
#define C_GREEN  0x34D399
#define C_WARN   0xFBBF24
#define C_NUM    0x38BDF8
#define C_KW     0xC084FC

static void geometry(const TextPane *p, int32_t *tx, int32_t *ty, int *rows, int *cols)
{
    *tx = p->x + p->gutter + 6;
    *ty = p->y + 5;
    *rows = (p->h - 6) / ROW_H;
    *cols = (p->w - p->gutter - 8 - BAR_W) / COL_W;
    if (*rows < 1) *rows = 1;
    if (*cols < 4) *cols = 4;
    if (*cols > VIEW_MAX - 2) *cols = VIEW_MAX - 2;
}

static int is_c_word(const char *w, int n)
{
    static const char *const kws[] = {
        "int", "long", "char", "void", "if", "else", "while", "for", "return", "break", "continue",
        "print", "prints", "print_int", "sleep_ms", "getpid", "uptime", "exit", "yield"
    };
    for (size_t i = 0; i < sizeof(kws) / sizeof(kws[0]); ++i)
        if ((int)kstrlen(kws[i]) == n && kstrncmp(kws[i], w, (size_t)n) == 0) return 1;
    return 0;
}

/* Colors of one line; in_comment carries over from line to line */
static void color_c(const char *s, int n, uint32_t *col, int *in_comment)
{
    int i = 0;
    while (i < n) {
        if (*in_comment) {
            if (s[i] == '*' && i + 1 < n && s[i + 1] == '/') { col[i] = col[i + 1] = C_GREEN; i += 2; *in_comment = 0; }
            else col[i++] = C_GREEN;
        } else if (s[i] == '/' && i + 1 < n && s[i + 1] == '/') {
            while (i < n) col[i++] = C_GREEN;
        } else if (s[i] == '/' && i + 1 < n && s[i + 1] == '*') {
            col[i] = col[i + 1] = C_GREEN;
            i += 2;
            *in_comment = 1;
        } else if (s[i] == '"' || s[i] == '\'') {
            char q = s[i];
            col[i++] = C_WARN;
            while (i < n) {
                char c = s[i];
                col[i++] = C_WARN;
                if (c == '\\' && i < n) col[i++] = C_WARN;
                else if (c == q) break;
            }
        } else if (te_wordch(s[i]) && !(s[i] >= '0' && s[i] <= '9')) {
            int a = i;
            while (i < n && te_wordch(s[i])) ++i;
            uint32_t c = is_c_word(s + a, i - a) ? C_KW : C_TEXT;
            while (a < i) col[a++] = c;
        } else if (s[i] >= '0' && s[i] <= '9') {
            while (i < n && te_wordch(s[i])) col[i++] = C_NUM;
        } else {
            col[i] = s[i] == '#' ? C_KW : C_TEXT;
            ++i;
        }
    }
}

static int comment_state(const TextEd *t, int upto)
{
    int in = 0;
    for (int i = 0; i < upto; ++i) {
        char c = t->b[i], d = t->b[i + 1];
        if (in) { if (c == '*' && d == '/') { in = 0; ++i; } }
        else if (c == '/' && d == '*') { in = 1; ++i; }
        else if (c == '/' && d == '/') { while (i < upto && t->b[i] != '\n') ++i; }
        else if (c == '"' || c == '\'') {
            for (++i; i < upto && t->b[i] != c && t->b[i] != '\n'; ++i)
                if (t->b[i] == '\\') ++i;
        }
    }
    return in;
}

static void bar(const TextPane *p, int lines, int top, int rows, int32_t *by, int32_t *bh)
{
    int32_t h = p->h - 4;
    int total = lines + rows - 1; /* one can scroll until the last line is on top */
    *bh = h * rows / (total > 0 ? total : 1);
    if (*bh < 16) *bh = 16;
    if (*bh > h) *bh = h;
    *by = p->y + 2 + (lines > 1 ? (int32_t)((int64_t)(h - *bh) * top / (lines - 1)) : 0);
}

void tp_draw(TextEd *t, const TextPane *p, int focused, int c_colors, uint32_t frame)
{
    static char view[VIEW_MAX];
    static uint32_t col[VIEW_MAX];
    int32_t tx, ty;
    int rows, cols;
    geometry(p, &tx, &ty, &rows, &cols);
    t->rows = rows;
    t->cols = cols;

    fb_fill_rect((uint32_t)p->x, (uint32_t)p->y, (uint32_t)p->w, (uint32_t)p->h, C_BG);
    if (p->gutter)
        fb_fill_rect((uint32_t)(p->x + 1), (uint32_t)(p->y + 1), (uint32_t)p->gutter, (uint32_t)(p->h - 2), C_GUTTER);
    fb_draw_rect((uint32_t)p->x, (uint32_t)p->y, (uint32_t)p->w, (uint32_t)p->h, frame);

    int lines = te_lines(t);
    if (t->top > lines - 1) t->top = lines - 1;
    int pos = te_line_pos(t, t->top);
    int in_comment = c_colors ? comment_state(t, pos) : 0;
    TextEd full = *t; /* same text, but seen from column 0, for the colors */
    full.left = 0;
    full.cols = VIEW_MAX - 1;

    for (int r = 0; r < rows && t->top + r < lines; ++r) {
        int32_t y = ty + r * ROW_H;
        int end = te_line_end(t, pos);
        if (p->gutter) {
            char num[12];
            ksnprintf(num, sizeof(num), "%4d", t->top + r + 1);
            fb_draw_text_scaled((uint32_t)(p->x + 4), (uint32_t)(y + 4), C_MUTED, 0, 1, 1, num);
        }
        int sa, sb;
        int n = te_view(&full, pos, view, VIEW_MAX, &sa, &sb);
        for (int i = 0; i < n; ++i) col[i] = C_TEXT;
        if (c_colors) color_c(view, n, col, &in_comment);
        sa -= t->left; sb -= t->left;
        if (sa < 0) sa = 0;
        if (sb > cols) sb = cols;
        if (sb > sa)
            fb_fill_rect((uint32_t)(tx + sa * COL_W), (uint32_t)(y - 1), (uint32_t)((sb - sa) * COL_W), ROW_H, C_SEL);
        for (int i = t->left; i < n && i < t->left + cols; ) {
            char run[64];
            int m = 0, a = i;
            while (i < n && i < t->left + cols && m < 63 && col[i] == col[a]) {
                run[m++] = view[i];
                ++i;
                if ((uint8_t)run[m - 1] >= 0x80) break; /* Latin-1 must not look like UTF-8 */
            }
            run[m] = '\0';
            fb_draw_text_scaled((uint32_t)(tx + (a - t->left) * COL_W), (uint32_t)(y + 4), col[a], 0, 1, 1, run);
        }
        if (focused && t->cur >= pos && t->cur <= end && ((timer_ticks() / 50) % 2) == 0) {
            int cc = te_col_of(t, t->cur) - t->left;
            if (cc >= 0 && cc <= cols)
                fb_fill_rect((uint32_t)(tx + cc * COL_W - 1), (uint32_t)y, 2, ROW_H - 2, 0xFFFFFF);
        }
        pos = end < t->n ? end + 1 : end;
    }

    int32_t by, bh;
    bar(p, lines, t->top, rows, &by, &bh);
    if ((lines > rows || t->top > 0) && rows > 1)
        fb_fill_rect((uint32_t)(p->x + p->w - BAR_W + 1), (uint32_t)by, BAR_W - 4, (uint32_t)bh, 0x334A6B);
}

int tp_mouse(TextEd *t, const TextPane *p, int32_t mx, int32_t my, int phase)
{
    static TextEd *bar_drag = 0;
    int32_t tx, ty;
    int rows, cols;
    geometry(p, &tx, &ty, &rows, &cols);
    if (phase == TP_UP) { bar_drag = 0; te_mouse_up(t); return 1; }
    if (phase == TP_DOWN) {
        if (mx < p->x || mx >= p->x + p->w || my < p->y || my >= p->y + p->h) return 0;
        if (mx >= p->x + p->w - BAR_W && rows > 1) bar_drag = t;
    }
    if (bar_drag == t) {
        int lines = te_lines(t);
        int32_t by, bh, span = p->h - 4;
        bar(p, lines, 0, rows, &by, &bh);
        span -= bh;
        int32_t at = my - (p->y + 2) - bh / 2;
        if (at < 0) at = 0;
        if (at > span) at = span;
        t->top = span > 0 ? (int)((int64_t)at * (lines - 1) / span) : 0;
        return 1;
    }
    int32_t dx = mx - tx + COL_W / 2, dy = my - ty;
    int c = dx < 0 ? -1 : dx / COL_W, r = dy < 0 ? (rows > 1 ? -1 : 0) : dy / ROW_H;
    if (rows == 1) r = 0;
    if (phase == TP_DOWN) {
        if (r >= rows) r = rows - 1;
        te_mouse_down(t, r, c < 0 ? 0 : c, timer_uptime_ms());
    } else {
        te_mouse_drag(t, r, c < 0 && t->left == 0 ? 0 : c);
    }
    return 1;
}

int tp_clip_key(TextEd *t, char c, char *msg, size_t cap)
{
    if (c == 3 || c == 24) {
        int a = te_sel_a(t), n = te_sel_b(t) - a;
        if (n == 0) { /* nothing selected: the whole line */
            a = te_line_start(t, t->cur);
            int e = te_line_end(t, t->cur);
            n = (e < t->n ? e + 1 : e) - a;
        }
        if (n == 0) { ksnprintf(msg, cap, "Nichts zum Kopieren"); return 1; }
        if (clip_set(t->b + a, (size_t)n) < 0) { ksnprintf(msg, cap, "Zu viel Text für die Zwischenablage"); return 1; }
        if (c == 24) (void)te_replace(t, a, n, 0, 0, TE_OTHER);
        if (c == 24) te_show(t);
        ksnprintf(msg, cap, c == 24 ? "Ausgeschnitten: %d Zeichen" : "Kopiert: %d Zeichen", n);
        return 1;
    }
    if (c == 22) {
        size_t n = 0;
        char *s = clip_dup(&n);
        if (!s || n == 0) ksnprintf(msg, cap, "Zwischenablage ist leer");
        else if (!te_insert(t, s, (int)n)) ksnprintf(msg, cap, "Kein Platz: Text wäre zu lang");
        else ksnprintf(msg, cap, "Eingefügt: %d Zeichen", (int)n);
        if (s) kfree(s);
        te_show(t);
        return 1;
    }
    return 0;
}
