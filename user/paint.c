#include "ted.h"
#include "umenu.h"

#define WIN_W     (g_win.w)
#define WIN_H     (g_win.h)
#define CANVAS_X  10
#define CANVAS_Y  34
#define PAL_W     132                 /* colors on the right */
#define CANVAS_W  g_cw                /* the sheet grows with the window */
#define CANVAS_H  g_ch
#define SHEET_MAX_W 1600
#define SHEET_MAX_H 1000

typedef enum {
    TOOL_PEN = 0,
    TOOL_LINE,
    TOOL_RECT,
    TOOL_CIRCLE,
    TOOL_FILL,
    TOOL_ERASER
} PaintTool;

static UWindow g_win;
static int32_t g_cw = 0, g_ch = 0;
static uint32_t *g_canvas = 0;
static uint32_t g_color = 0x38BDF8;
static int g_size = 3;
static PaintTool g_tool = TOOL_PEN;
static int g_has_anchor = 0;
static int32_t g_ax = 0, g_ay = 0;
static char g_path[128] = "/home/bild.bmp";
static int g_running = 1;

static const uint32_t g_pal[16] = {
    0x000000, 0xFFFFFF, 0x94A3B8, 0x334155,
    0xEF4444, 0xF97316, 0xFACC15, 0x22C55E,
    0x14B8A6, 0x38BDF8, 0x2563EB, 0x8B5CF6,
    0xEC4899, 0xA855F7, 0x78350F, 0x0B1220
};

static int pt_in(int32_t px, int32_t py, int32_t rx, int32_t ry, int32_t rw, int32_t rh)
{
    return px >= rx && px < (rx + rw) && py >= ry && py < (ry + rh);
}

/* Makes the sheet at least this large; what is drawn stays */
static void sheet_size(int32_t w, int32_t h)
{
    if (w < g_cw) w = g_cw;
    if (h < g_ch) h = g_ch;
    if (w > SHEET_MAX_W) w = SHEET_MAX_W;
    if (h > SHEET_MAX_H) h = SHEET_MAX_H;
    if (w == g_cw && h == g_ch) return;
    uint32_t *n = (uint32_t *)malloc((size_t)w * (size_t)h * 4u);
    if (!n) return;
    for (int32_t y = 0; y < h; ++y)
        for (int32_t x = 0; x < w; ++x)
            n[y * w + x] = x < g_cw && y < g_ch ? g_canvas[y * g_cw + x] : 0xFFFFFF;
    free(g_canvas);
    g_canvas = n;
    g_cw = w;
    g_ch = h;
}

/* ---- undo: copies of the whole sheet ---- */
#define UNDO_N 10
typedef struct { uint32_t *px; int32_t w, h; } Sheet;
static Sheet g_un[UNDO_N], g_re[UNDO_N];
static int g_nun = 0, g_nre = 0, g_changed = 0;
static int g_fixed = 0; /* a loaded picture keeps its size */

static void sheet_push(Sheet *st, int *n)
{
    Sheet c = { (uint32_t *)malloc((size_t)g_cw * (size_t)g_ch * 4u), g_cw, g_ch };
    if (!c.px) return;
    memcpy(c.px, g_canvas, (size_t)g_cw * (size_t)g_ch * 4u);
    if (*n == UNDO_N) { free(st[0].px); memmove(st, st + 1, (UNDO_N - 1) * sizeof(Sheet)); --*n; }
    st[(*n)++] = c;
}

static void before_change(void)
{
    sheet_push(g_un, &g_nun);
    while (g_nre > 0) free(g_re[--g_nre].px);
    g_changed = 1;
}

static void sheet_back(Sheet *from, int *nf, Sheet *to, int *nt)
{
    if (*nf == 0) return;
    sheet_push(to, nt);
    Sheet c = from[--*nf];
    free(g_canvas);
    g_canvas = c.px;
    g_cw = c.w;
    g_ch = c.h;
}

static void show_last(void) /* the sheet as it was before the current stroke */
{
    if (g_nun && g_un[g_nun - 1].w == g_cw && g_un[g_nun - 1].h == g_ch)
        memcpy(g_canvas, g_un[g_nun - 1].px, (size_t)g_cw * (size_t)g_ch * 4u);
}

static void canvas_clear(uint32_t col)
{
    for (int i = 0; i < CANVAS_W * CANVAS_H; ++i) g_canvas[i] = col;
    g_has_anchor = 0;
}

static void canvas_dot(int32_t x, int32_t y, int r, uint32_t col)
{
    for (int32_t dy = -r; dy <= r; ++dy) {
        for (int32_t dx = -r; dx <= r; ++dx) {
            if (dx * dx + dy * dy <= r * r) {
                int32_t nx = x + dx, ny = y + dy;
                if (nx >= 0 && ny >= 0 && nx < CANVAS_W && ny < CANVAS_H) {
                    g_canvas[ny * CANVAS_W + nx] = col;
                }
            }
        }
    }
}

static void canvas_line(int32_t x0, int32_t y0, int32_t x1, int32_t y1, int r, uint32_t col)
{
    int32_t dx = (x1 > x0) ? (x1 - x0) : (x0 - x1);
    int32_t sx = (x0 < x1) ? 1 : -1;
    int32_t dy = -((y1 > y0) ? (y1 - y0) : (y0 - y1));
    int32_t sy = (y0 < y1) ? 1 : -1;
    int32_t err = dx + dy;
    for (;;) {
        canvas_dot(x0, y0, r, col);
        if (x0 == x1 && y0 == y1) break;
        int32_t e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

static void canvas_rect(int32_t x0, int32_t y0, int32_t x1, int32_t y1, int r, uint32_t col)
{
    canvas_line(x0, y0, x1, y0, r, col);
    canvas_line(x1, y0, x1, y1, r, col);
    canvas_line(x1, y1, x0, y1, r, col);
    canvas_line(x0, y1, x0, y0, r, col);
}

static void canvas_circle(int32_t cx, int32_t cy, int32_t rad, int r, uint32_t col)
{
    if (rad < 1) rad = 1;
    int steps = rad * 6;
    if (steps < 32) steps = 32;
    if (steps > 6000) steps = 6000;
    for (int i = 0; i < steps; ++i) {
        double a = (double)i * 2.0 * 3.14159265 / (double)steps;
        int32_t px = cx + (int32_t)((double)rad * cos(a));
        int32_t py = cy + (int32_t)((double)rad * sin(a));
        canvas_dot(px, py, r, col);
    }
}

static void canvas_fill(int32_t sx, int32_t sy, uint32_t new_col)
{
    if (sx < 0 || sy < 0 || sx >= CANVAS_W || sy >= CANVAS_H) return;
    uint32_t old_col = g_canvas[sy * CANVAS_W + sx];
    if (old_col == new_col) return;

    int32_t *qx = (int32_t *)malloc(CANVAS_W * CANVAS_H * sizeof(int32_t));
    int32_t *qy = (int32_t *)malloc(CANVAS_W * CANVAS_H * sizeof(int32_t));
    if (!qx || !qy) { free(qx); free(qy); return; }

    int head = 0, tail = 0;
    qx[head] = sx; qy[head] = sy; head++;
    g_canvas[sy * CANVAS_W + sx] = new_col;

    static const int dx[4] = { 1, -1, 0, 0 };
    static const int dy[4] = { 0, 0, 1, -1 };
    while (tail < head) {
        int32_t x = qx[tail], y = qy[tail];
        tail++;
        for (int k = 0; k < 4; ++k) {
            int32_t nx = x + dx[k], ny = y + dy[k];
            if (nx >= 0 && ny >= 0 && nx < CANVAS_W && ny < CANVAS_H) {
                if (g_canvas[ny * CANVAS_W + nx] == old_col) {
                    g_canvas[ny * CANVAS_W + nx] = new_col;
                    qx[head] = nx; qy[head] = ny; head++;
                }
            }
        }
    }
    free(qx); free(qy);
}

static void wr_le16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v & 0xFF); p[1] = (uint8_t)(v >> 8); }
static void wr_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFF); p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF); p[3] = (uint8_t)(v >> 24);
}

static int save_bmp(const char *path)
{
    uint32_t row_bytes = (uint32_t)CANVAS_W * 3u;
    uint32_t img_bytes = row_bytes * (uint32_t)CANVAS_H;
    uint32_t tot = 54u + img_bytes;
    uint8_t *buf = (uint8_t *)malloc(tot);
    if (!buf) { snprintf(g_status, sizeof(g_status), "Kein Speicher"); return -1; }
    memset(buf, 0, 54);
    buf[0] = 'B'; buf[1] = 'M';
    wr_le32(buf + 2, tot);
    wr_le32(buf + 10, 54);
    wr_le32(buf + 14, 40);
    wr_le32(buf + 18, CANVAS_W);
    wr_le32(buf + 22, CANVAS_H);
    wr_le16(buf + 26, 1);
    wr_le16(buf + 28, 24);
    wr_le32(buf + 34, img_bytes);

    for (int y = 0; y < CANVAS_H; ++y) {
        int src_y = CANVAS_H - 1 - y;
        uint8_t *dst = buf + 54u + (uint32_t)y * row_bytes;
        for (int x = 0; x < CANVAS_W; ++x) {
            uint32_t c = g_canvas[src_y * CANVAS_W + x];
            dst[x * 3 + 0] = (uint8_t)(c & 0xFF);
            dst[x * 3 + 1] = (uint8_t)((c >> 8) & 0xFF);
            dst[x * 3 + 2] = (uint8_t)((c >> 16) & 0xFF);
        }
    }

    int fd = sys_open(path, O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0) { free(buf); snprintf(g_status, sizeof(g_status), "Fehler: %s", path); return -1; }
    int ok = sys_write(fd, buf, tot) == (int64_t)tot;
    if (sys_close(fd) != 0) ok = 0; /* written to the disk here */
    free(buf);
    if (!ok) { snprintf(g_status, sizeof(g_status), "NICHT gespeichert: %s", path); return -1; }
    snprintf(g_status, sizeof(g_status), "Gespeichert: %s (%u KiB)", path, (unsigned)(tot / 1024u));
    return 0;
}

static int load_bmp(const char *path)
{
    int fd = sys_open(path, O_RDONLY);
    if (fd < 0) { snprintf(g_status, sizeof(g_status), "Nicht gefunden: %s", path); return -1; }
    uint8_t hdr[54];
    if (sys_read(fd, hdr, 54) != 54 || hdr[0] != 'B' || hdr[1] != 'M') {
        sys_close(fd); snprintf(g_status, sizeof(g_status), "Kein gültiges BMP"); return -1;
    }
    uint32_t off = (uint32_t)hdr[10] | ((uint32_t)hdr[11] << 8) | ((uint32_t)hdr[12] << 16) | ((uint32_t)hdr[13] << 24);
    int32_t bw = (int32_t)((uint32_t)hdr[18] | ((uint32_t)hdr[19] << 8) | ((uint32_t)hdr[20] << 16) | ((uint32_t)hdr[21] << 24));
    int32_t bh = (int32_t)((uint32_t)hdr[22] | ((uint32_t)hdr[23] << 8) | ((uint32_t)hdr[24] << 16) | ((uint32_t)hdr[25] << 24));
    uint16_t bpp = (uint16_t)(hdr[28] | (hdr[29] << 8));
    if (bw <= 0 || bw > 20000 || bh == 0 || bh > 20000 || bh < -20000 || (bpp != 24 && bpp != 32)) {
        sys_close(fd); snprintf(g_status, sizeof(g_status), "Nur 24/32-Bit BMP"); return -1;
    }
    int top_down = (bh < 0);
    if (bh < 0) bh = -bh;
    uint32_t stride = (((uint32_t)bw * bpp + 31u) / 32u) * 4u;
    uint8_t *row = (uint8_t *)malloc(stride);
    if (!row) { sys_close(fd); return -1; }
    sys_lseek(fd, (int64_t)off, SEEK_SET);
    /* The sheet becomes exactly as large as the picture */
    int32_t sw = bw < SHEET_MAX_W ? bw : SHEET_MAX_W, sh = bh < SHEET_MAX_H ? bh : SHEET_MAX_H;
    uint32_t *sheet = (uint32_t *)malloc((size_t)sw * (size_t)sh * 4u);
    if (!sheet) { free(row); sys_close(fd); return -1; }
    free(g_canvas);
    g_canvas = sheet;
    g_cw = sw;
    g_ch = sh;
    g_fixed = 1;
    canvas_clear(0xFFFFFF);
    for (int32_t r = 0; r < bh; ++r) {
        uint32_t got = 0;
        int64_t k;
        while (got < stride && (k = sys_read(fd, row + got, stride - got)) > 0) got += (uint32_t)k; /* 4 KB at a time */
        if (got < stride) break;
        int32_t dy = top_down ? r : (bh - 1 - r);
        if (dy < 0 || dy >= CANVAS_H) continue;
        int bps = bpp / 8;
        for (int32_t x = 0; x < bw && x < CANVAS_W; ++x) {
            uint32_t b = row[x * bps + 0], g = row[x * bps + 1], rd = row[x * bps + 2];
            g_canvas[dy * CANVAS_W + x] = (rd << 16) | (g << 8) | b;
        }
    }
    free(row);
    sys_close(fd);
    snprintf(g_status, sizeof(g_status), "Geladen: %s", path);
    return 0;
}

enum { M_NEW = 1, M_OPEN, M_SAVE, M_SAVEAS, M_QUIT, M_UNDO, M_REDO, M_TOOL, M_SIZE = M_TOOL + 6 };
static const MbItem m_file[] = {
    { "Neues Bild", 0, M_NEW }, { "Öffnen ...", 0, M_OPEN }, { "Speichern", "Strg+S", M_SAVE }, { "Speichern unter ...", 0, M_SAVEAS },
    { "-", 0, 0 }, { "Beenden", "Esc", M_QUIT }, { 0, 0, 0 }
};
static const MbItem m_edit[] = { { "Rückgängig", "Strg+Z", M_UNDO }, { "Wiederholen", "Strg+Y", M_REDO }, { 0, 0, 0 } };
static const MbItem m_tool[] = {
    { "Stift", "1", M_TOOL + TOOL_PEN }, { "Linie", "2", M_TOOL + TOOL_LINE }, { "Rechteck", "3", M_TOOL + TOOL_RECT },
    { "Kreis", "4", M_TOOL + TOOL_CIRCLE }, { "Fläche füllen", "5", M_TOOL + TOOL_FILL }, { "Radierer", "6", M_TOOL + TOOL_ERASER }, { 0, 0, 0 }
};
static const MbItem m_size[] = { { "1 Pixel", 0, M_SIZE + 0 }, { "3 Pixel", 0, M_SIZE + 1 }, { "6 Pixel", 0, M_SIZE + 2 }, { "12 Pixel", 0, M_SIZE + 3 }, { 0, 0, 0 } };
static const MbMenu g_menus[] = { { "Datei", m_file }, { "Bearbeiten", m_edit }, { "Werkzeug", m_tool }, { "Pinsel", m_size }, { 0, 0 } };
static const int g_sizes[4] = { 1, 3, 6, 12 };
static const char *const g_tool_names[6] = { "Stift", "Linie", "Rechteck", "Kreis", "Füllen", "Radierer" };

static int menu_state(int cmd)
{
    if (cmd == M_UNDO) return g_nun ? 0 : MB_OFF;
    if (cmd == M_REDO) return g_nre ? 0 : MB_OFF;
    if (cmd >= M_SIZE) return g_size == g_sizes[cmd - M_SIZE] ? MB_CHECK : 0;
    if (cmd >= M_TOOL) return (int)g_tool == cmd - M_TOOL ? MB_CHECK : 0;
    return 0;
}

/* Visible part of the sheet */
static int32_t view_w(void) { int32_t w = WIN_W - CANVAS_X - PAL_W; return w < g_cw ? w : g_cw; }
static int32_t view_h(void) { int32_t h = WIN_H - CANVAS_Y - 32; return h < g_ch ? h : g_ch; }

/* Colors: two columns, as high as the window allows */
static void pal_rect(int i, int32_t *x, int32_t *y, int32_t *w, int32_t *h)
{
    int32_t step = (WIN_H - CANVAS_Y - 32 - 70) / 8;
    if (step > 38) step = 38;
    if (step < 14) step = 14;
    *x = WIN_W - PAL_W + 14 + (i % 2) * 56;
    *y = CANVAS_Y + 16 + (i / 2) * step;
    *w = 50;
    *h = step - 6;
}

static void render_ui(void)
{
    uwin_clear(&g_win, 0x0B1220);
    int32_t vw = view_w(), vh = view_h();
    uwin_rect_outline(&g_win, CANVAS_X - 1, CANVAS_Y - 1, vw + 2, vh + 2, 0x38BDF8);
    for (int32_t y = 0; y < vh; ++y)
        memcpy(g_win.fb + (CANVAS_Y + y) * g_win.w + CANVAS_X, g_canvas + y * g_cw, (size_t)vw * 4u);

    int32_t x, y, w, h, px = WIN_W - PAL_W + 14;
    uwin_text(&g_win, px, CANVAS_Y + 2, 0x38BDF8, 1, "Farben");
    for (int i = 0; i < 16; ++i) {
        pal_rect(i, &x, &y, &w, &h);
        uwin_rect(&g_win, x, y, w, h, g_pal[i]);
        uwin_rect_outline(&g_win, x, y, w, h, (g_color == g_pal[i]) ? 0xFFFFFF : 0x334155);
    }
    uwin_text(&g_win, px, y + h + 10, 0x94A3B8, 1, "Aktiv:");
    uwin_rect(&g_win, px, y + h + 22, 106, 22, g_color);
    uwin_rect_outline(&g_win, px, y + h + 22, 106, 22, 0xFFFFFF);

    uwin_rect(&g_win, 0, WIN_H - 24, WIN_W, 24, 0x131F36);
    char st[220];
    snprintf(st, sizeof(st), "%s%s | %s, %d px | %dx%d | %s", g_path, g_changed ? "*" : "", g_tool_names[g_tool], g_size, (int)g_cw, (int)g_ch, g_status);
    uwin_text(&g_win, 10, WIN_H - 16, 0xCBD5E1, 1, st);
    um_draw(&g_win);
    ted_dlg_draw(&g_win);
    uwin_flush(&g_win);
}

static int may_discard(int action)
{
    if (!g_changed || g_ask == action) { g_ask = 0; return 1; }
    g_ask = action;
    snprintf(g_status, sizeof(g_status), "Nicht gespeichert! Nochmal = verwerfen");
    return 0;
}

static void save_to(const char *path)
{
    if (save_bmp(path) != 0) return;
    if (path != g_path) snprintf(g_path, sizeof(g_path), "%s", path);
    g_changed = 0;
    g_dlg = 0;
}

static void dialog_result(int what, const char *path)
{
    FileStat fs;
    if (what == 2) {
        size_t n = strlen(path);
        if (path[0] != '/' || n < 5 || strcmp(path + n - 4, ".bmp") != 0) { snprintf(g_status, sizeof(g_status), "Name mit ganzem Pfad und .bmp angeben"); return; }
        if (strcmp(path, g_path) != 0 && sys_stat(path, &fs) == 0 && g_ask != 9) { g_ask = 9; snprintf(g_status, sizeof(g_status), "Die Datei gibt es schon. Nochmal = ersetzen"); return; }
        g_ask = 0;
        save_to(path);
    } else if (what == 1 && may_discard(2)) {
        before_change();
        if (load_bmp(path) == 0) { snprintf(g_path, sizeof(g_path), "%s", path); g_changed = 0; g_dlg = 0; }
    }
}

static void command(int cmd)
{
    if (cmd != M_NEW && cmd != M_QUIT) g_ask = 0;
    if (cmd == M_NEW) { if (may_discard(1)) { before_change(); g_fixed = 0; sheet_size(WIN_W - CANVAS_X - PAL_W, WIN_H - CANVAS_Y - 32); canvas_clear(0xFFFFFF); g_changed = 0; snprintf(g_path, sizeof(g_path), "/home/bild.bmp"); snprintf(g_status, sizeof(g_status), "Neues Bild"); } }
    else if (cmd == M_OPEN || cmd == M_SAVEAS) ted_dlg_open(g_path);
    else if (cmd == M_SAVE) save_to(g_path);
    else if (cmd == M_QUIT) { if (may_discard(3)) g_running = 0; }
    else if (cmd == M_UNDO) { sheet_back(g_un, &g_nun, g_re, &g_nre); g_changed = 1; }
    else if (cmd == M_REDO) { sheet_back(g_re, &g_nre, g_un, &g_nun); g_changed = 1; }
    else if (cmd >= M_SIZE) g_size = g_sizes[cmd - M_SIZE];
    else if (cmd >= M_TOOL) g_tool = (PaintTool)(cmd - M_TOOL);
}

static void draw_shape(int32_t cx, int32_t cy)
{
    if (g_tool == TOOL_LINE) canvas_line(g_ax, g_ay, cx, cy, g_size, g_color);
    else if (g_tool == TOOL_RECT) canvas_rect(g_ax, g_ay, cx, cy, g_size, g_color);
    else if (g_tool == TOOL_CIRCLE) {
        int32_t dx = cx - g_ax, dy = cy - g_ay;
        canvas_circle(g_ax, g_ay, (int32_t)sqrt((double)(dx * dx + dy * dy)), g_size, g_color);
    }
}

/* Drawing: press, pull, let go */
static void pointer(int32_t mx, int32_t my, int phase) /* 0 down, 1 move, 2 up */
{
    int32_t cx = mx - CANVAS_X, cy = my - CANVAS_Y, x, y, w, h;
    if (phase == 0) {
        for (int i = 0; i < 16; ++i) {
            pal_rect(i, &x, &y, &w, &h);
            if (pt_in(mx, my, x, y, w, h)) { g_color = g_pal[i]; return; }
        }
        if (cx < 0 || cy < 0 || cx >= view_w() || cy >= view_h()) return;
        before_change();
        g_ask = 0;
        if (g_tool == TOOL_FILL) { canvas_fill(cx, cy, g_color); return; }
        g_ax = cx; g_ay = cy;
        g_has_anchor = 1;
    }
    if (!g_has_anchor) return;
    if (g_tool == TOOL_PEN || g_tool == TOOL_ERASER) {
        uint32_t c = (g_tool == TOOL_ERASER) ? 0xFFFFFF : g_color;
        canvas_line(g_ax, g_ay, cx, cy, g_size, c);
        canvas_dot(cx, cy, g_size, c);
        g_ax = cx; g_ay = cy;
    } else {
        show_last();
        draw_shape(cx, cy);
    }
    if (phase == 2) g_has_anchor = 0;
}

int main(int argc, char **argv)
{
    if (uwin_open(&g_win, "MariniOS Paint Studio", 680, 500) < 0) return 1;
    uwin_resizable(&g_win, 400, 300);
    um_init(g_menus, menu_state);
    snprintf(g_status, sizeof(g_status), "Mit gedrückter Maustaste zeichnen");
    sheet_size(WIN_W - CANVAS_X - PAL_W, WIN_H - CANVAS_Y - 32);
    if (argc > 1 && argv[1] && argv[1][0] && load_bmp(argv[1]) == 0) snprintf(g_path, sizeof(g_path), "%s", argv[1]);
    render_ui();

    while (g_running) {
        WinEvent ev;
        int dirty = 0;
        while (uwin_poll(&g_win, &ev) == 1) {
            if (ev.type == EV_CLOSE) { g_running = 0; break; }
            if (ev.type == EV_RESIZE) { if (!g_fixed) sheet_size(WIN_W - CANVAS_X - PAL_W, WIN_H - CANVAS_Y - 32); dirty = 1; continue; }
            if (g_dlg) {
                char path[128];
                int r = ev.type == EV_KEY ? ted_dlg_key(ev.key, path, sizeof(path)) : ev.type == EV_MOUSE && ev.btn ? ted_dlg_click(&g_win, ev.x, ev.y, path, sizeof(path)) : 0;
                if (ev.type == EV_WHEEL) ted_dlg_wheel(ev.y);
                if (r) dialog_result(r, path);
                dirty = 1;
                continue;
            }
            int cmd = g_has_anchor ? MB_NONE : um_event(&g_win, &ev);
            if (cmd > 0) command(cmd);
            if (cmd != MB_NONE) { dirty = 1; continue; }
            if (ev.type == EV_KEY) {
                if (ev.key == 27) command(M_QUIT);
                else if (ev.key == 26) command(M_UNDO);
                else if (ev.key == 25) command(M_REDO);
                else if (ev.key == KEY_CTRL_S) command(M_SAVE);
                else if (ev.key >= '1' && ev.key <= '6') command(M_TOOL + (int)ev.key - '1');
                dirty = 1;
            } else if (ev.type == EV_MOUSE && ev.btn) {
                pointer(ev.x, ev.y, 0);
                dirty = 1;
            } else if ((ev.type == EV_MOVE || ev.type == EV_UP) && g_has_anchor) {
                pointer(ev.x, ev.y, ev.type == EV_UP ? 2 : 1);
                dirty = 1;
            }
        }
        if (dirty && g_running) render_ui();
        sys_sleep(20);
    }
    uwin_destroy(&g_win);
    return 0;
}
