#include "ted.h"
#include "umenu.h"

#define WIN_W (g_win.w)
#define WIN_H (g_win.h)
#define VIEW_X 8
#define VIEW_Y 32
#define VIEW_W (WIN_W - 16)
#define VIEW_H (WIN_H - 62)
#define MAX_IMGS 64

static UWindow g_win;
static uint32_t *g_img = 0;
static int32_t g_img_w = 0, g_img_h = 0;
static int g_zoom = 100; /* 25..400% */
static char g_paths[MAX_IMGS][128];
static int g_img_cnt = 0;
static int g_img_idx = 0;
static int g_running = 1;

static int ends_ci(const char *s, const char *sfx)
{
    size_t ls = strlen(s), lf = strlen(sfx);
    if (ls < lf) return 0;
    const char *p = s + ls - lf;
    for (size_t i = 0; i < lf; ++i) {
        char a = p[i], b = sfx[i];
        if (a >= 'A' && a <= 'Z') a += 32;
        if (b >= 'A' && b <= 'Z') b += 32;
        if (a != b) return 0;
    }
    return 1;
}

static void scan_dir(const char *dir)
{
    static DirEntry ents[200];
    int n = sys_readdir(dir, ents, 200);
    for (int i = 0; i < n && g_img_cnt < MAX_IMGS; ++i) {
        if (ents[i].type == 1 && (ends_ci(ents[i].name, ".bmp") || ends_ci(ents[i].name, ".ppm"))) {
            snprintf(g_paths[g_img_cnt++], 128, "%s/%s", dir, ents[i].name);
        }
    }
}

static void generate_prism_demo(void)
{
    free(g_img);
    g_img_w = 320; g_img_h = 240;
    g_img = (uint32_t *)malloc((size_t)g_img_w * (size_t)g_img_h * 4u);
    if (!g_img) return;
    for (int y = 0; y < g_img_h; ++y) {
        for (int x = 0; x < g_img_w; ++x) {
            uint8_t r = (uint8_t)(12 + (x * 40) / g_img_w);
            uint8_t g = (uint8_t)(22 + (y * 65) / g_img_h);
            uint8_t b = (uint8_t)(54 + ((x + y) * 90) / (g_img_w + g_img_h));
            g_img[y * g_img_w + x] = ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
        }
    }
    /* Glowing triangle prism */
    for (int y = 40; y < 200; ++y) {
        int hw = ((y - 40) * 90) / 160;
        int cx = 160;
        for (int dx = -hw; dx <= hw; ++dx) {
            int px = cx + dx;
            if (px < 0 || px >= g_img_w) continue;
            int edge = (dx <= -hw + 2 || dx >= hw - 2 || y >= 197);
            if (edge) {
                g_img[y * g_img_w + px] = 0x38BDF8;
            } else {
                uint8_t rr = (uint8_t)(40 + ((dx + 90) * 180) / 180);
                uint8_t gg = (uint8_t)(90 + ((y - 40) * 130) / 160);
                uint8_t bb = 240;
                g_img[y * g_img_w + px] = ((uint32_t)rr << 16) | ((uint32_t)gg << 8) | bb;
            }
        }
    }
    snprintf(g_status, sizeof(g_status), "MariniOS Prism Demo (320x240) - erstelle BMPs mit Paint!");
}

static uint32_t rd_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint16_t rd_le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

static int load_image_file(const char *path)
{
    int fd = sys_open(path, O_RDONLY);
    if (fd < 0) return -1;

    FileStat st;
    if (sys_stat(path, &st) != 0 || st.size < 16 || st.size > 4u * 1024u * 1024u) {
        sys_close(fd);
        return -1;
    }
    uint8_t *raw = (uint8_t *)malloc((size_t)st.size);
    if (!raw) { sys_close(fd); return -1; }
    size_t got = 0;
    while (got < (size_t)st.size) {
        int64_t r = sys_read(fd, raw + got, (size_t)st.size - got);
        if (r <= 0) break;
        got += (size_t)r;
    }
    sys_close(fd);

    if (got >= 54 && raw[0] == 'B' && raw[1] == 'M') {
        uint32_t off = rd_le32(raw + 10);
        int32_t bw = (int32_t)rd_le32(raw + 18);
        int32_t bh = (int32_t)rd_le32(raw + 22);
        uint16_t bpp = rd_le16(raw + 28);
        int top_down = (bh < 0);
        if (bh < 0) bh = -bh;
        if (bw <= 0 || bh <= 0 || bw > 2048 || bh > 2048 || (bpp != 24 && bpp != 32)) {
            free(raw); return -1;
        }
        uint32_t *pix = (uint32_t *)malloc((size_t)bw * (size_t)bh * 4u);
        if (!pix) { free(raw); return -1; }
        uint32_t stride = (((uint32_t)bw * bpp + 31u) / 32u) * 4u;
        int bps = bpp / 8;
        for (int32_t r = 0; r < bh; ++r) {
            size_t row_off = (size_t)off + (size_t)r * stride;
            if (row_off + (size_t)bw * (size_t)bps > got) break;
            int32_t dy = top_down ? r : (bh - 1 - r);
            const uint8_t *src = raw + row_off;
            for (int32_t x = 0; x < bw; ++x) {
                uint32_t b = src[x * bps + 0], g = src[x * bps + 1], rd = src[x * bps + 2];
                pix[dy * bw + x] = (rd << 16) | (g << 8) | b;
            }
        }
        free(raw);
        free(g_img);
        g_img = pix; g_img_w = bw; g_img_h = bh; g_zoom = 100;
        snprintf(g_status, sizeof(g_status), "%s (%dx%d, %u-bit BMP)", path, (int)bw, (int)bh, (unsigned)bpp);
        return 0;
    }

    if (got >= 11 && raw[0] == 'P' && raw[1] == '6') {
        size_t i = 2;
        int vals[3] = { 0, 0, 0 }, vi = 0;
        while (i < got && vi < 3) {
            while (i < got && (raw[i] == ' ' || raw[i] == '\t' || raw[i] == '\r' || raw[i] == '\n')) i++;
            if (i < got && raw[i] == '#') { while (i < got && raw[i] != '\n') i++; continue; }
            int v = 0;
            while (i < got && raw[i] >= '0' && raw[i] <= '9') { v = v * 10 + (raw[i] - '0'); i++; }
            vals[vi++] = v;
        }
        i++; /* single whitespace after maxval */
        int bw = vals[0], bh = vals[1];
        if (vi == 3 && bw > 0 && bh > 0 && bw <= 2048 && bh <= 2048 && i + (size_t)bw * (size_t)bh * 3u <= got) {
            uint32_t *pix = (uint32_t *)malloc((size_t)bw * (size_t)bh * 4u);
            if (pix) {
                for (int k = 0; k < bw * bh; ++k) {
                    uint32_t r = raw[i + k * 3 + 0], g = raw[i + k * 3 + 1], b = raw[i + k * 3 + 2];
                    pix[k] = (r << 16) | (g << 8) | b;
                }
                free(raw);
                free(g_img);
                g_img = pix; g_img_w = bw; g_img_h = bh; g_zoom = 100;
                snprintf(g_status, sizeof(g_status), "%s (%dx%d PPM)", path, bw, bh);
                return 0;
            }
        }
    }

    free(raw);
    return -1;
}

enum { M_OPEN = 1, M_SCAN, M_QUIT, M_PREV, M_NEXT, M_IN, M_OUT, M_FULL, M_FIT };
static const MbItem m_file[] = { { "Öffnen ...", 0, M_OPEN }, { "Bilder neu suchen", 0, M_SCAN }, { "-", 0, 0 }, { "Beenden", "Esc", M_QUIT }, { 0, 0, 0 } };
static const MbItem m_img[] = {
    { "Vorheriges Bild", "<-", M_PREV }, { "Nächstes Bild", "->", M_NEXT }, { "-", 0, 0 }, { "Vergrößern", "+", M_IN }, { "Verkleinern", "-", M_OUT },
    { "Originalgröße", 0, M_FULL }, { "An Fenster anpassen", 0, M_FIT }, { 0, 0, 0 }
};
static const MbMenu g_menus[] = { { "Datei", m_file }, { "Bild", m_img }, { 0, 0 } };
static int g_fit = 0;

static int menu_state(int cmd)
{
    if (cmd == M_FIT) return g_fit ? MB_CHECK : 0;
    if (cmd == M_FULL) return !g_fit && g_zoom == 100 ? MB_CHECK : 0;
    if (cmd == M_PREV || cmd == M_NEXT) return g_img_cnt > 1 ? 0 : MB_OFF;
    return 0;
}

static void fit_zoom(void)
{
    if (!g_fit || g_img_w <= 0 || g_img_h <= 0) return;
    int a = (int)((int64_t)(VIEW_W - 4) * 100 / g_img_w), b = (int)((int64_t)(VIEW_H - 4) * 100 / g_img_h);
    g_zoom = a < b ? a : b;
    if (g_zoom < 1) g_zoom = 1;
    if (g_zoom > 800) g_zoom = 800;
}

static void rescan(void)
{
    g_img_cnt = 0;
    scan_dir("/home");
    scan_dir("/disk");
    scan_dir("/usb");
}

static void command(int cmd)
{
    if (cmd == M_OPEN) ted_dlg_open(g_img_cnt ? g_paths[g_img_idx] : "/home/bild.bmp");
    else if (cmd == M_SCAN) {
        rescan();
        g_img_idx = 0;
        snprintf(g_status, sizeof(g_status), "%d Bilder gefunden", g_img_cnt);
        if (g_img_cnt > 0) load_image_file(g_paths[0]);
    } else if (cmd == M_QUIT) g_running = 0;
    else if ((cmd == M_PREV || cmd == M_NEXT) && g_img_cnt > 0) {
        g_img_idx = (g_img_idx + (cmd == M_NEXT ? 1 : g_img_cnt - 1)) % g_img_cnt;
        load_image_file(g_paths[g_img_idx]);
    } else if (cmd == M_IN) { g_fit = 0; g_zoom = g_zoom < 25 ? 25 : g_zoom / 25 * 25 + 25; if (g_zoom > 800) g_zoom = 800; }
    else if (cmd == M_OUT) { g_fit = 0; g_zoom = (g_zoom - 1) / 25 * 25; if (g_zoom < 10) g_zoom = 10; }
    else if (cmd == M_FULL) { g_fit = 0; g_zoom = 100; }
    else if (cmd == M_FIT) g_fit = !g_fit;
}

static void render_ui(void)
{
    uwin_clear(&g_win, 0x0B1220);
    fit_zoom();

    /* Viewport */
    uwin_rect(&g_win, VIEW_X, VIEW_Y, VIEW_W, VIEW_H, 0x070B14);
    uwin_rect_outline(&g_win, VIEW_X, VIEW_Y, VIEW_W, VIEW_H, 0x2A3F5F);

    if (g_img && g_img_w > 0 && g_img_h > 0) {
        int32_t dw = (g_img_w * g_zoom) / 100;
        int32_t dh = (g_img_h * g_zoom) / 100;
        if (dw < 1) dw = 1;
        if (dh < 1) dh = 1;
        int32_t ox = VIEW_X + (VIEW_W - dw) / 2;
        int32_t oy = VIEW_Y + (VIEW_H - dh) / 2;
        for (int32_t y = 0; y < dh; ++y) {
            int32_t py = oy + y;
            if (py < VIEW_Y + 1 || py >= VIEW_Y + VIEW_H - 1) continue;
            int32_t sy = (y * g_img_h) / dh;
            for (int32_t x = 0; x < dw; ++x) {
                int32_t px = ox + x;
                if (px < VIEW_X + 1 || px >= VIEW_X + VIEW_W - 1) continue;
                int32_t sx = (x * g_img_w) / dw;
                g_win.fb[py * g_win.w + px] = g_img[sy * g_img_w + sx];
            }
        }
    }

    uwin_rect(&g_win, 0, WIN_H - 24, WIN_W, 24, 0x131F36);
    char st[160];
    snprintf(st, sizeof(st), "%s | Zoom %d%%", g_status, g_zoom);
    uwin_text(&g_win, 10, WIN_H - 16, 0xCBD5E1, 1, st);
    um_draw(&g_win);
    ted_dlg_draw(&g_win);
    uwin_flush(&g_win);
}

int main(int argc, char **argv)
{
    if (uwin_open(&g_win, "MariniOS Image Viewer", 640, 480) < 0) return 1;
    uwin_resizable(&g_win, 320, 220);
    um_init(g_menus, menu_state);

    rescan();
    if (argc > 1 && argv[1] && argv[1][0]) {
        if (load_image_file(argv[1]) != 0) generate_prism_demo();
    } else if (g_img_cnt > 0) {
        if (load_image_file(g_paths[0]) != 0) generate_prism_demo();
    } else {
        generate_prism_demo();
    }
    render_ui();

    while (g_running) {
        WinEvent ev;
        int dirty = 0;
        while (uwin_poll(&g_win, &ev) == 1) {
            if (ev.type == EV_CLOSE) { g_running = 0; break; }
            if (g_dlg) {
                char path[128];
                int r = ev.type == EV_KEY ? ted_dlg_key(ev.key, path, sizeof(path)) : ev.type == EV_MOUSE && ev.btn ? ted_dlg_click(&g_win, ev.x, ev.y, path, sizeof(path)) : 0;
                if (ev.type == EV_WHEEL) ted_dlg_wheel(ev.y);
                if (r && load_image_file(path) == 0) g_dlg = 0; /* there is nothing to save here */
                else if (r) snprintf(g_status, sizeof(g_status), "Das ist kein lesbares Bild (BMP oder PPM)");
                dirty = 1;
                continue;
            }
            int cmd = um_event(&g_win, &ev);
            if (cmd > 0) command(cmd);
            if (cmd != MB_NONE || ev.type == EV_RESIZE) { dirty = 1; continue; }
            if (ev.type == EV_KEY) {
                if (ev.key == 27 || ev.key == 'q') { g_running = 0; break; }
                command(ev.key == '+' || ev.key == '=' ? M_IN : ev.key == '-' ? M_OUT : ev.key == KEY_RIGHT ? M_NEXT : ev.key == KEY_LEFT ? M_PREV : 0);
                dirty = 1;
            } else if (ev.type == EV_WHEEL) {
                command(ev.y > 0 ? M_IN : M_OUT);
                dirty = 1;
            }
        }
        if (dirty && g_running) render_ui();
        sys_sleep(20);
    }
    free(g_img);
    uwin_destroy(&g_win);
    return 0;
}
