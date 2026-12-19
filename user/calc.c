#include "libc.h"

#define WIN_W 320
#define WIN_H 430

#define COL_BG      0x0B1220
#define COL_DISP    0x09111E
#define COL_BORDER  0x2A3F5F
#define COL_ACCENT  0x38BDF8
#define COL_TEXT    0xF1F5F9
#define COL_MUTED   0x94A3B8

static UWindow g_win;
static char g_expr[96] = "0";
static char g_res[48]  = "0";
static char g_status[48] = "Bereit (Tastatur oder Maus)";
static int  g_just_eval = 0;
static int  g_running = 1;

typedef struct {
    const char *lbl;
    uint32_t bg;
    uint32_t border;
} CalcKey;

static const CalcKey g_keys[6][5] = {
    { {"C",   0x7F1D1D, 0xFCA5A5}, {"<-",  0x334155, 0x94A3B8}, {"(",   0x1E293B, 0x60A5FA}, {")",   0x1E293B, 0x60A5FA}, {"/",  0x1E3A5F, 0x38BDF8} },
    { {"sin", 0x1E293B, 0xA78BFA}, {"cos", 0x1E293B, 0xA78BFA}, {"sqrt",0x1E293B, 0xA78BFA}, {"x^2", 0x1E293B, 0xA78BFA}, {"1/x",0x1E293B, 0xA78BFA} },
    { {"7",   0x162238, 0x2A3F5F}, {"8",   0x162238, 0x2A3F5F}, {"9",   0x162238, 0x2A3F5F}, {"*",   0x1E3A5F, 0x38BDF8}, {"pi", 0x1E293B, 0xFBBF24} },
    { {"4",   0x162238, 0x2A3F5F}, {"5",   0x162238, 0x2A3F5F}, {"6",   0x162238, 0x2A3F5F}, {"-",   0x1E3A5F, 0x38BDF8}, {"%",  0x1E293B, 0x38BDF8} },
    { {"1",   0x162238, 0x2A3F5F}, {"2",   0x162238, 0x2A3F5F}, {"3",   0x162238, 0x2A3F5F}, {"+",   0x1E3A5F, 0x38BDF8}, {"Copy",0x1E293B,0x34D399} },
    { {"0",   0x162238, 0x2A3F5F}, {".",   0x162238, 0x2A3F5F}, {"+/-", 0x162238, 0x2A3F5F}, {"=",   0x047857, 0x34D399}, {"Exit",0x3F1D2B,0xF472B6} }
};

/* Recursive-descent expression parser */
static const char *g_p = 0;
static int g_err = 0;

static void skip_sp(void) { while (*g_p == ' ') g_p++; }

static double parse_expr(void);

static double parse_factor(void)
{
    skip_sp();
    if (*g_p == '+') { g_p++; return parse_factor(); }
    if (*g_p == '-') { g_p++; return -parse_factor(); }
    if (*g_p == '(') {
        g_p++;
        double v = parse_expr();
        skip_sp();
        if (*g_p == ')') g_p++;
        else g_err = 1;
        return v;
    }
    if (strncmp(g_p, "pi", 2) == 0) {
        g_p += 2;
        return 3.14159265358979323846;
    }
    if ((*g_p >= '0' && *g_p <= '9') || *g_p == '.') {
        char *end = 0;
        double v = strtod_simple(g_p, &end);
        if (end == g_p) { g_err = 1; return 0.0; }
        g_p = end;
        return v;
    }
    g_err = 1;
    return 0.0;
}

static double parse_term(void)
{
    double v = parse_factor();
    for (;;) {
        skip_sp();
        if (*g_p == '*') { g_p++; v *= parse_factor(); }
        else if (*g_p == '/') {
            g_p++;
            double d = parse_factor();
            if (fabs(d) < 1e-12) { g_err = 1; return 0.0; }
            v /= d;
        } else if (*g_p == '%') {
            g_p++;
            double d = parse_factor();
            if (fabs(d) < 1e-12) { g_err = 1; return 0.0; }
            v = fmod(v, d);
        } else break;
    }
    return v;
}

static double parse_expr(void)
{
    double v = parse_term();
    for (;;) {
        skip_sp();
        if (*g_p == '+') { g_p++; v += parse_term(); }
        else if (*g_p == '-') { g_p++; v -= parse_term(); }
        else break;
    }
    return v;
}

static void fmt_num(double v, char *out, size_t cap)
{
    if (fabs(v) < 1e-12) v = 0.0;
    snprintf(out, cap, "%.8g", v);
}

static void evaluate_expr(void)
{
    g_p = g_expr;
    g_err = 0;
    double v = parse_expr();
    skip_sp();
    if (g_err || *g_p != '\0') {
        snprintf(g_res, sizeof(g_res), "Syntaxfehler");
        snprintf(g_status, sizeof(g_status), "Fehler im Ausdruck");
        return;
    }
    fmt_num(v, g_res, sizeof(g_res));
    snprintf(g_status, sizeof(g_status), "OK");
    g_just_eval = 1;
}

static void append_token(const char *t)
{
    int is_op = (strlen(t) == 1 && (t[0] == '+' || t[0] == '-' || t[0] == '*' || t[0] == '/' || t[0] == '%'));
    if (strcmp(g_expr, "0") == 0 && !is_op && strcmp(t, ".") != 0) {
        g_expr[0] = '\0';
    } else if (g_just_eval) {
        if (is_op) {
            strncpy(g_expr, g_res, sizeof(g_expr) - 1);
            g_expr[sizeof(g_expr) - 1] = '\0';
        } else if (t[0] >= '0' && t[0] <= '9') {
            g_expr[0] = '\0';
        }
        g_just_eval = 0;
    }
    if (strlen(g_expr) + strlen(t) + 1 < sizeof(g_expr)) {
        size_t l = strlen(g_expr);
        strcpy(g_expr + l, t);
    }
}

static void apply_unary(const char *op)
{
    g_p = g_expr;
    g_err = 0;
    double v = parse_expr();
    if (g_err) return;
    if (strcmp(op, "sin") == 0) v = sin(v * 3.14159265358979323846 / 180.0);
    else if (strcmp(op, "cos") == 0) v = cos(v * 3.14159265358979323846 / 180.0);
    else if (strcmp(op, "sqrt") == 0) {
        if (v < 0) { snprintf(g_res, sizeof(g_res), "Domain Err"); return; }
        v = sqrt(v);
    } else if (strcmp(op, "x^2") == 0) v = v * v;
    else if (strcmp(op, "1/x") == 0) {
        if (fabs(v) < 1e-12) { snprintf(g_res, sizeof(g_res), "Div/0"); return; }
        v = 1.0 / v;
    } else if (strcmp(op, "+/-") == 0) v = -v;
    fmt_num(v, g_res, sizeof(g_res));
    strncpy(g_expr, g_res, sizeof(g_expr) - 1);
    g_expr[sizeof(g_expr) - 1] = '\0';
    g_just_eval = 1;
}

static void press_label(const char *lbl)
{
    if (strcmp(lbl, "Exit") == 0) { g_running = 0; return; }
    if (strcmp(lbl, "C") == 0) {
        strcpy(g_expr, "0"); strcpy(g_res, "0"); g_just_eval = 0;
        snprintf(g_status, sizeof(g_status), "Geloescht");
        return;
    }
    if (strcmp(lbl, "<-") == 0) {
        size_t l = strlen(g_expr);
        if (l > 1) g_expr[l - 1] = '\0';
        else strcpy(g_expr, "0");
        g_just_eval = 0;
        return;
    }
    if (strcmp(lbl, "=") == 0) { evaluate_expr(); return; }
    if (strcmp(lbl, "Copy") == 0) {
        int n = sys_clip_set(g_res, strlen(g_res));
        snprintf(g_status, sizeof(g_status), "Kopiert (%d B)", n);
        return;
    }
    if (strcmp(lbl, "sin") == 0 || strcmp(lbl, "cos") == 0 || strcmp(lbl, "sqrt") == 0 ||
        strcmp(lbl, "x^2") == 0 || strcmp(lbl, "1/x") == 0 || strcmp(lbl, "+/-") == 0) {
        apply_unary(lbl);
        return;
    }
    append_token(lbl);
}

static void render_ui(void)
{
    uwin_clear(&g_win, COL_BG);

    /* Display panel */
    uwin_rect(&g_win, 12, 12, WIN_W - 24, 86, COL_DISP);
    uwin_rect_outline(&g_win, 12, 12, WIN_W - 24, 86, COL_ACCENT);

    size_t elen = strlen(g_expr);
    const char *edisp = (elen > 34) ? (g_expr + elen - 34) : g_expr;
    uwin_text(&g_win, 22, 22, COL_MUTED, 1, edisp);

    size_t rlen = strlen(g_res);
    int32_t rx = WIN_W - 22 - (int32_t)rlen * 16;
    if (rx < 20) rx = 20;
    uwin_text(&g_win, rx, 52, COL_TEXT, 2, g_res);

    /* 6x5 button grid */
    int32_t bw = 54, bh = 44, gap = 6;
    int32_t sx = 12, sy = 108;
    for (int r = 0; r < 6; ++r) {
        for (int c = 0; c < 5; ++c) {
            int32_t bx = sx + c * (bw + gap);
            int32_t by = sy + r * (bh + gap);
            const CalcKey *k = &g_keys[r][c];
            uwin_rect(&g_win, bx, by, bw, bh, k->bg);
            uwin_rect_outline(&g_win, bx, by, bw, bh, k->border);
            int32_t tw = (int32_t)strlen(k->lbl) * 8;
            uwin_text(&g_win, bx + (bw - tw) / 2, by + (bh - 8) / 2, COL_TEXT, 1, k->lbl);
        }
    }

    uwin_rect(&g_win, 0, WIN_H - 22, WIN_W, 22, 0x131F36);
    uwin_text(&g_win, 10, WIN_H - 15, COL_MUTED, 1, g_status);
    uwin_flush(&g_win);
}

int main(void)
{
    if (uwin_open(&g_win, "MariniOS Calculator", WIN_W, WIN_H) < 0) return 1;
    render_ui();

    while (g_running) {
        WinEvent ev;
        int dirty = 0;
        while (uwin_poll(&g_win, &ev) == 1) {
            if (ev.type == EV_CLOSE) { g_running = 0; break; }
            if (ev.type == EV_KEY) {
                uint32_t k = ev.key;
                if (k == 27) { g_running = 0; break; }
                else if (k == 3) press_label("Copy");
                else if (k == '\n' || k == '=') press_label("=");
                else if (k == '\b' || k == 127) press_label("<-");
                else if (k == 'c' || k == 'C') press_label("C");
                else if ((k >= '0' && k <= '9') || k == '.' || k == '+' || k == '-' ||
                         k == '*' || k == '/' || k == '(' || k == ')' || k == '%') {
                    char s[2] = { (char)k, '\0' };
                    append_token(s);
                }
                dirty = 1;
            } else if (ev.type == EV_MOUSE && ev.btn) {
                int32_t bw = 54, bh = 44, gap = 6, sx = 12, sy = 108;
                for (int r = 0; r < 6; ++r) {
                    for (int c = 0; c < 5; ++c) {
                        int32_t bx = sx + c * (bw + gap);
                        int32_t by = sy + r * (bh + gap);
                        if (ev.x >= bx && ev.x < bx + bw && ev.y >= by && ev.y < by + bh) {
                            press_label(g_keys[r][c].lbl);
                            dirty = 1;
                        }
                    }
                }
            }
        }
        if (dirty && g_running) render_ui();
        sys_sleep(20);
    }
    uwin_destroy(&g_win);
    return 0;
}
