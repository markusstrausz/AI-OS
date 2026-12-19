#include "libc.h"

#define WIN_W     680
#define WIN_H     500
#define CANVAS_X  12
#define CANVAS_Y  68
#define CANVAS_W  520
#define CANVAS_H  396

typedef enum {
    TOOL_PEN = 0,
    TOOL_LINE,
    TOOL_RECT,
    TOOL_CIRCLE,
    TOOL_FILL,
    TOOL_ERASER
} PaintTool;

static UWindow g_win;
static uint32_t g_canvas[CANVAS_W * CANVAS_H];
static uint32_t g_color = 0x38BDF8;
static int g_size = 3;
static PaintTool g_tool = TOOL_PEN;
static int g_has_anchor = 0;
static int32_t g_ax = 0, g_ay = 0;
static char g_path[128] = "/home/bild.bmp";
static char g_status[80] = "Klicke auf Canvas zum Zeichnen";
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
    if (steps > 360) steps = 360;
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
    sys_write(fd, buf, tot);
    sys_close(fd);
    free(buf);
    snprintf(g_status, sizeof(g_status), "Gespeichert: %s (%u KiB)", path, (unsigned)(tot / 1024u));
    return 0;
}

static int load_bmp(const char *path)
{
    int fd = sys_open(path, O_RDONLY);
    if (fd < 0) { snprintf(g_status, sizeof(g_status), "Nicht gefunden: %s", path); return -1; }
    uint8_t hdr[54];
    if (sys_read(fd, hdr, 54) != 54 || hdr[0] != 'B' || hdr[1] != 'M') {
        sys_close(fd); snprintf(g_status, sizeof(g_status), "Kein gueltiges BMP"); return -1;
    }
    uint32_t off = (uint32_t)hdr[10] | ((uint32_t)hdr[11] << 8) | ((uint32_t)hdr[12] << 16) | ((uint32_t)hdr[13] << 24);
    int32_t bw = (int32_t)((uint32_t)hdr[18] | ((uint32_t)hdr[19] << 8) | ((uint32_t)hdr[20] << 16) | ((uint32_t)hdr[21] << 24));
    int32_t bh = (int32_t)((uint32_t)hdr[22] | ((uint32_t)hdr[23] << 8) | ((uint32_t)hdr[24] << 16) | ((uint32_t)hdr[25] << 24));
    uint16_t bpp = (uint16_t)(hdr[28] | (hdr[29] << 8));
    if (bw <= 0 || bh == 0 || (bpp != 24 && bpp != 32)) {
        sys_close(fd); snprintf(g_status, sizeof(g_status), "Nur 24/32-Bit BMP"); return -1;
    }
    int top_down = (bh < 0);
    if (bh < 0) bh = -bh;
    uint32_t stride = (((uint32_t)bw * bpp + 31u) / 32u) * 4u;
    uint8_t *row = (uint8_t *)malloc(stride);
    if (!row) { sys_close(fd); return -1; }
    sys_lseek(fd, (int64_t)off, SEEK_SET);
    canvas_clear(0xFFFFFF);
    for (int32_t r = 0; r < bh; ++r) {
        if (sys_read(fd, row, stride) <= 0) break;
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

static void render_ui(void)
{
    uwin_clear(&g_win, 0x0B1220);

    /* Top bar: tools + file actions */
    uwin_rect(&g_win, 0, 0, WIN_W, 60, 0x131F36);
    uwin_rect(&g_win, 0, 60, WIN_W, 1, 0x2A3F5F);

    static const char *tlbls[6] = { "Stift", "Linie", "Recht", "Kreis", "Fuell", "Radier" };
    for (int i = 0; i < 6; ++i) {
        int32_t bx = 10 + i * 62;
        int sel = ((int)g_tool == i);
        uwin_rect(&g_win, bx, 8, 56, 22, sel ? 0x1D4ED8 : 0x1E293B);
        uwin_rect_outline(&g_win, bx, 8, 56, 22, sel ? 0x38BDF8 : 0x475569);
        int tw = (int)strlen(tlbls[i]) * 8;
        uwin_text(&g_win, bx + (56 - tw) / 2, 15, 0xF1F5F9, 1, tlbls[i]);
    }

    static const char *flbls[4] = { "Clear", "Laden", "Save /home", "Save /disk" };
    static const uint32_t fcols[4] = { 0xEF4444, 0x38BDF8, 0x34D399, 0xFBBF24 };
    int32_t fx = 392;
    for (int i = 0; i < 4; ++i) {
        int32_t bw = (i < 2) ? 54 : 84;
        uwin_rect(&g_win, fx, 8, bw, 22, 0x1E293B);
        uwin_rect_outline(&g_win, fx, 8, bw, 22, fcols[i]);
        int tw = (int)strlen(flbls[i]) * 8;
        uwin_text(&g_win, fx + (bw - tw) / 2, 15, 0xF1F5F9, 1, flbls[i]);
        fx += bw + 4;
    }

    /* Brush size row */
    uwin_text(&g_win, 10, 41, 0x94A3B8, 1, "Pinsel:");
    static const int sizes[4] = { 1, 3, 6, 12 };
    static const char *slbls[4] = { "1px", "3px", "6px", "12p" };
    for (int i = 0; i < 4; ++i) {
        int32_t bx = 72 + i * 44;
        int sel = (g_size == sizes[i]);
        uwin_rect(&g_win, bx, 36, 38, 18, sel ? 0x0F766E : 0x1E293B);
        uwin_rect_outline(&g_win, bx, 36, 38, 18, sel ? 0x2DD4BF : 0x475569);
        uwin_text(&g_win, bx + 7, 41, 0xF1F5F9, 1, slbls[i]);
    }

    /* Canvas blit */
    uwin_rect_outline(&g_win, CANVAS_X - 1, CANVAS_Y - 1, CANVAS_W + 2, CANVAS_H + 2, 0x38BDF8);
    for (int y = 0; y < CANVAS_H; ++y) {
        uint32_t *dst = g_win.fb + (CANVAS_Y + y) * g_win.w + CANVAS_X;
        memcpy(dst, g_canvas + y * CANVAS_W, CANVAS_W * 4u);
    }

    /* Right color palette panel */
    int32_t px0 = CANVAS_X + CANVAS_W + 16;
    uwin_text(&g_win, px0, CANVAS_Y + 2, 0x38BDF8, 1, "Farben");
    for (int i = 0; i < 16; ++i) {
        int col = i % 2, row = i / 2;
        int32_t cx = px0 + col * 58;
        int32_t cy = CANVAS_Y + 20 + row * 38;
        uwin_rect(&g_win, cx, cy, 50, 30, g_pal[i]);
        uwin_rect_outline(&g_win, cx, cy, 50, 30, (g_color == g_pal[i]) ? 0xFFFFFF : 0x334155);
    }
    uwin_text(&g_win, px0, CANVAS_Y + 332, 0x94A3B8, 1, "Aktiv:");
    uwin_rect(&g_win, px0, CANVAS_Y + 346, 108, 28, g_color);
    uwin_rect_outline(&g_win, px0, CANVAS_Y + 346, 108, 28, 0xFFFFFF);

    /* Statusbar */
    uwin_rect(&g_win, 0, WIN_H - 24, WIN_W, 24, 0x131F36);
    uwin_text(&g_win, 10, WIN_H - 16, 0xCBD5E1, 1, g_status);
    uwin_flush(&g_win);
}

static void handle_mouse(int32_t mx, int32_t my)
{
    for (int i = 0; i < 6; ++i) {
        if (pt_in(mx, my, 10 + i * 62, 8, 56, 22)) {
            g_tool = (PaintTool)i;
            g_has_anchor = 0;
            return;
        }
    }
    int32_t fx = 392;
    for (int i = 0; i < 4; ++i) {
        int32_t bw = (i < 2) ? 54 : 84;
        if (pt_in(mx, my, fx, 8, bw, 22)) {
            if (i == 0) { canvas_clear(0xFFFFFF); snprintf(g_status, sizeof(g_status), "Canvas geloescht"); }
            else if (i == 1) { if (load_bmp("/disk/bild.bmp") != 0) load_bmp("/home/bild.bmp"); }
            else if (i == 2) { strcpy(g_path, "/home/bild.bmp"); save_bmp(g_path); }
            else if (i == 3) { strcpy(g_path, "/disk/bild.bmp"); save_bmp(g_path); }
            return;
        }
        fx += bw + 4;
    }

    static const int sizes[4] = { 1, 3, 6, 12 };
    for (int i = 0; i < 4; ++i) {
        if (pt_in(mx, my, 72 + i * 44, 36, 38, 18)) { g_size = sizes[i]; return; }
    }

    int32_t px0 = CANVAS_X + CANVAS_W + 16;
    for (int i = 0; i < 16; ++i) {
        int col = i % 2, row = i / 2;
        if (pt_in(mx, my, px0 + col * 58, CANVAS_Y + 20 + row * 38, 50, 30)) {
            g_color = g_pal[i];
            return;
        }
    }

    if (pt_in(mx, my, CANVAS_X, CANVAS_Y, CANVAS_W, CANVAS_H)) {
        int32_t cx = mx - CANVAS_X, cy = my - CANVAS_Y;
        if (g_tool == TOOL_PEN || g_tool == TOOL_ERASER) {
            uint32_t c = (g_tool == TOOL_ERASER) ? 0xFFFFFF : g_color;
            if (g_has_anchor) canvas_line(g_ax, g_ay, cx, cy, g_size, c);
            else canvas_dot(cx, cy, g_size, c);
            g_ax = cx; g_ay = cy; g_has_anchor = 1;
        } else if (g_tool == TOOL_FILL) {
            canvas_fill(cx, cy, g_color);
            snprintf(g_status, sizeof(g_status), "Flaeche gefuellt");
        } else {
            if (!g_has_anchor) {
                g_ax = cx; g_ay = cy; g_has_anchor = 1;
                snprintf(g_status, sizeof(g_status), "Startpunkt (%d,%d) - Ziel klicken", (int)cx, (int)cy);
            } else {
                if (g_tool == TOOL_LINE) canvas_line(g_ax, g_ay, cx, cy, g_size, g_color);
                else if (g_tool == TOOL_RECT) canvas_rect(g_ax, g_ay, cx, cy, g_size, g_color);
                else if (g_tool == TOOL_CIRCLE) {
                    int32_t dx = cx - g_ax, dy = cy - g_ay;
                    int32_t rad = (int32_t)sqrt((double)(dx * dx + dy * dy));
                    canvas_circle(g_ax, g_ay, rad, g_size, g_color);
                }
                g_has_anchor = 0;
                snprintf(g_status, sizeof(g_status), "Form gezeichnet");
            }
        }
    }
}

int main(int argc, char **argv)
{
    if (uwin_open(&g_win, "MariniOS Paint Studio", WIN_W, WIN_H) < 0) return 1;
    canvas_clear(0xFFFFFF);
    if (argc > 1 && argv[1] && argv[1][0]) load_bmp(argv[1]);
    render_ui();

    while (g_running) {
        WinEvent ev;
        int dirty = 0;
        while (uwin_poll(&g_win, &ev) == 1) {
            if (ev.type == EV_CLOSE) { g_running = 0; break; }
            if (ev.type == EV_KEY) {
                if (ev.key == 27) { g_running = 0; break; }
                if (ev.key == ' ') g_has_anchor = 0;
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
