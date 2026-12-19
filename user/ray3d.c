#include "libc.h"

#define WIN_W 480
#define WIN_H 360
#define MAP_W 16
#define MAP_H 16

static UWindow g_win;

/* 0=empty, 1=blue brick, 2=purple neon, 3=emerald tech, 4=amber core */
static int g_map[MAP_H][MAP_W] = {
    {1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1},
    {1,0,0,0,0,0,2,0,0,0,0,0,0,3,0,1},
    {1,0,0,2,0,0,2,0,0,4,0,0,0,3,0,1},
    {1,0,0,2,0,0,0,0,0,4,0,0,0,0,0,1},
    {1,0,0,0,0,1,1,0,0,0,0,3,3,0,0,1},
    {1,0,2,2,0,1,0,0,0,0,0,3,0,0,0,1},
    {1,0,0,0,0,0,0,0,4,0,0,0,0,2,0,1},
    {1,3,3,0,0,0,0,0,0,0,0,0,0,2,0,1},
    {1,0,0,0,0,2,0,0,0,0,1,1,0,0,0,1},
    {1,0,4,0,0,2,0,0,3,0,1,0,0,0,0,1},
    {1,0,4,0,0,0,0,0,3,0,0,0,4,4,0,1},
    {1,0,0,0,1,0,0,0,0,0,0,0,4,0,0,1},
    {1,0,2,0,1,0,3,3,0,2,0,0,0,0,0,1},
    {1,0,2,0,0,0,3,0,0,2,0,0,3,3,0,1},
    {1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,1},
    {1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1}
};

typedef struct { double x, y; int collected; } Gem;
static Gem g_gems[6] = {
    { 3.5, 1.5, 0 }, { 8.5, 2.5, 0 }, { 12.5, 5.5, 0 },
    { 3.5, 9.5, 0 }, { 11.5, 13.5, 0 }, { 7.5, 11.5, 0 }
};

static double g_px = 1.5, g_py = 1.5;
static double g_dx = 1.0, g_dy = 0.0;
static double g_cx = 0.0, g_cy = 0.66;
static int g_score = 0;

static uint32_t wall_color(int id, int side, double dist)
{
    uint8_t r = 100, g = 180, b = 255;
    if (id == 1)      { r = 56;  g = 189; b = 248; }
    else if (id == 2) { r = 192; g = 132; b = 252; }
    else if (id == 3) { r = 52;  g = 211; b = 153; }
    else if (id == 4) { r = 251; g = 191; b = 36;  }

    double shade = 1.0 / (1.0 + dist * 0.22);
    if (side) shade *= 0.72;
    if (shade < 0.12) shade = 0.12;
    return ((uint32_t)(r * shade) << 16) | ((uint32_t)(g * shade) << 8) | (uint32_t)(b * shade);
}

static void rotate_cam(double ang)
{
    double ca = cos(ang), sa = sin(ang);
    double ndx = g_dx * ca - g_dy * sa;
    g_dy = g_dx * sa + g_dy * ca;
    g_dx = ndx;
    double ncx = g_cx * ca - g_cy * sa;
    g_cy = g_cx * sa + g_cy * ca;
    g_cx = ncx;
}

static void move_player(double mx, double my)
{
    double nx = g_px + mx;
    double ny = g_py + my;
    if (nx > 0.2 && nx < MAP_W - 1.2 && g_map[(int)g_py][(int)nx] == 0) g_px = nx;
    if (ny > 0.2 && ny < MAP_H - 1.2 && g_map[(int)ny][(int)g_px] == 0) g_py = ny;

    for (int i = 0; i < 6; ++i) {
        if (!g_gems[i].collected) {
            double dx = g_px - g_gems[i].x, dy = g_py - g_gems[i].y;
            if (dx * dx + dy * dy < 0.45) {
                g_gems[i].collected = 1;
                g_score++;
                sys_audio_beep(880 + (uint32_t)g_score * 110, 60);
            }
        }
    }
}

static void render_frame(uint64_t fps)
{
    /* Ceiling & floor gradients */
    int32_t half = WIN_H / 2;
    for (int32_t y = 0; y < WIN_H; ++y) {
        uint32_t c;
        if (y < half) {
            uint8_t b = (uint8_t)(28 + ((half - y) * 30) / half);
            c = ((uint32_t)8 << 16) | ((uint32_t)14 << 8) | b;
        } else {
            uint8_t s = (uint8_t)(16 + ((y - half) * 28) / half);
            c = ((uint32_t)s << 16) | ((uint32_t)(s + 4) << 8) | (uint32_t)(s + 14);
        }
        uint32_t *row = g_win.fb + y * g_win.w;
        for (int32_t x = 0; x < WIN_W; ++x) row[x] = c;
    }

    double zbuf[WIN_W];
    for (int x = 0; x < WIN_W; ++x) {
        double cam_x = 2.0 * (double)x / (double)WIN_W - 1.0;
        double rdx = g_dx + g_cx * cam_x;
        double rdy = g_dy + g_cy * cam_x;
        int map_x = (int)g_px, map_y = (int)g_py;

        double ddx = (fabs(rdx) < 1e-6) ? 1e30 : fabs(1.0 / rdx);
        double ddy = (fabs(rdy) < 1e-6) ? 1e30 : fabs(1.0 / rdy);
        int step_x, step_y;
        double sdx, sdy;

        if (rdx < 0) { step_x = -1; sdx = (g_px - map_x) * ddx; }
        else         { step_x =  1; sdx = (map_x + 1.0 - g_px) * ddx; }
        if (rdy < 0) { step_y = -1; sdy = (g_py - map_y) * ddy; }
        else         { step_y =  1; sdy = (map_y + 1.0 - g_py) * ddy; }

        int hit = 0, side = 0;
        while (!hit) {
            if (sdx < sdy) { sdx += ddx; map_x += step_x; side = 0; }
            else           { sdy += ddy; map_y += step_y; side = 1; }
            if (map_x < 0 || map_y < 0 || map_x >= MAP_W || map_y >= MAP_H) { hit = 1; break; }
            if (g_map[map_y][map_x] > 0) hit = g_map[map_y][map_x];
        }
        double perp = side ? (sdy - ddy) : (sdx - ddx);
        if (perp < 0.05) perp = 0.05;
        zbuf[x] = perp;

        int32_t lh = (int32_t)((double)WIN_H / perp);
        int32_t y0 = -lh / 2 + half; if (y0 < 0) y0 = 0;
        int32_t y1 =  lh / 2 + half; if (y1 >= WIN_H) y1 = WIN_H - 1;
        uint32_t col = wall_color(hit, side, perp);
        for (int32_t y = y0; y <= y1; ++y) {
            g_win.fb[y * g_win.w + x] = col;
        }
    }

    /* Project uncollected glowing gems */
    double inv_det = 1.0 / (g_cx * g_dy - g_dx * g_cy);
    for (int i = 0; i < 6; ++i) {
        if (g_gems[i].collected) continue;
        double sx = g_gems[i].x - g_px, sy = g_gems[i].y - g_py;
        double tx = inv_det * (g_dy * sx - g_dx * sy);
        double ty = inv_det * (-g_cy * sx + g_cx * sy);
        if (ty <= 0.15) continue;
        int32_t scr_x = (int32_t)(((double)WIN_W / 2.0) * (1.0 + tx / ty));
        int32_t rad = (int32_t)(18.0 / ty);
        if (rad < 2) rad = 2;
        if (rad > 28) rad = 28;
        if (scr_x >= 0 && scr_x < WIN_W && ty < zbuf[scr_x]) {
            uwin_circle(&g_win, scr_x, half + (int32_t)(28.0 / ty), rad, 0xFACC15);
            uwin_circle(&g_win, scr_x, half + (int32_t)(28.0 / ty), rad / 2, 0xFFFFFF);
        }
    }

    /* Minimap top-right */
    int32_t mmx = WIN_W - MAP_W * 4 - 10, mmy = 10;
    uwin_rect(&g_win, mmx - 2, mmy - 2, MAP_W * 4 + 4, MAP_H * 4 + 4, 0x09111E);
    for (int y = 0; y < MAP_H; ++y) {
        for (int x = 0; x < MAP_W; ++x) {
            if (g_map[y][x]) uwin_rect(&g_win, mmx + x * 4, mmy + y * 4, 4, 4, 0x38BDF8);
        }
    }
    for (int i = 0; i < 6; ++i) {
        if (!g_gems[i].collected)
            uwin_rect(&g_win, mmx + (int)g_gems[i].x * 4, mmy + (int)g_gems[i].y * 4, 3, 3, 0xFACC15);
    }
    uwin_rect(&g_win, mmx + (int)g_px * 4, mmy + (int)g_py * 4, 4, 4, 0x22C55E);

    /* HUD */
    char hud[64];
    snprintf(hud, sizeof(hud), "Prism3D | Kristalle: %d/6 | FPS:%llu | WASD/Pfeile Q:Exit",
             g_score, (unsigned long long)fps);
    uwin_rect(&g_win, 0, WIN_H - 22, WIN_W, 22, 0x09111E);
    uwin_text(&g_win, 8, WIN_H - 15, g_score == 6 ? 0x4ADE80 : 0xE2E8F0, 1, hud);
    uwin_flush(&g_win);
}

int main(void)
{
    if (uwin_open(&g_win, "MariniOS 3D Raycaster", WIN_W, WIN_H) < 0) return 1;

    int running = 1;
    uint64_t last_ms = sys_uptime(), fps = 30;
    while (running) {
        WinEvent ev;
        while (uwin_poll(&g_win, &ev) == 1) {
            if (ev.type == EV_CLOSE) { running = 0; break; }
            if (ev.type == EV_KEY) {
                uint32_t k = ev.key;
                if (k == 27 || k == 'q' || k == 'Q') { running = 0; break; }
                else if (k == 'w' || k == 'W' || k == KEY_UP)    move_player(g_dx * 0.25, g_dy * 0.25);
                else if (k == 's' || k == 'S' || k == KEY_DOWN)  move_player(-g_dx * 0.25, -g_dy * 0.25);
                else if (k == 'a' || k == 'A' || k == KEY_LEFT)  rotate_cam(-0.14);
                else if (k == 'd' || k == 'D' || k == KEY_RIGHT) rotate_cam(0.14);
                else if (k == 'e' || k == 'E') move_player(-g_dy * 0.2, g_dx * 0.2);
            }
        }
        uint64_t now = sys_uptime();
        uint64_t dt = (now > last_ms) ? (now - last_ms) : 16;
        last_ms = now;
        fps = (dt > 0) ? (1000ULL / dt) : 60;
        render_frame(fps);
        sys_sleep(20);
    }
    uwin_destroy(&g_win);
    return 0;
}
