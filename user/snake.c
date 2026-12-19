#include "libc.h"

#define GRID_W 24
#define GRID_H 18
#define CELL   18
#define HUD_H  32
#define WIN_W  (GRID_W * CELL)
#define WIN_H  (HUD_H + GRID_H * CELL)

static int sx[GRID_W * GRID_H];
static int sy[GRID_W * GRID_H];
static int slen, dir, next_dir;
static int fx, fy, score, highscore, dead, paused;

static void load_hi(void)
{
    int fd = sys_open("/disk/snake.hi", O_RDONLY);
    if (fd < 0) fd = sys_open("/home/snake.hi", O_RDONLY);
    if (fd >= 0) {
        char buf[32];
        int64_t r = sys_read(fd, buf, sizeof(buf) - 1);
        if (r > 0) { buf[r] = '\0'; highscore = atoi(buf); }
        sys_close(fd);
    }
}

static void save_hi(void)
{
    char buf[32];
    snprintf(buf, sizeof(buf), "%d\n", highscore);
    int fd = sys_open("/disk/snake.hi", O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0) fd = sys_open("/home/snake.hi", O_WRONLY | O_CREAT | O_TRUNC);
    if (fd >= 0) {
        sys_write(fd, buf, strlen(buf));
        sys_close(fd);
    }
}

static void spawn_food(void)
{
    for (int tries = 0; tries < 200; ++tries) {
        int x = (int)(sys_rand() % GRID_W);
        int y = (int)(sys_rand() % GRID_H);
        int ok = 1;
        for (int i = 0; i < slen; ++i)
            if (sx[i] == x && sy[i] == y) { ok = 0; break; }
        if (ok) { fx = x; fy = y; return; }
    }
}

static void reset_game(void)
{
    slen = 4;
    for (int i = 0; i < slen; ++i) { sx[i] = GRID_W / 2 - i; sy[i] = GRID_H / 2; }
    dir = 1; next_dir = 1; /* 0=U, 1=R, 2=D, 3=L */
    score = 0; dead = 0; paused = 0;
    spawn_food();
}

int main(int argc, char **argv)
{
    (void)argc; (void)argv;
    UWindow win;
    if (uwin_open(&win, "Snake (Ring 3)", WIN_W, WIN_H) != 0)
        return 1;

    load_hi();
    reset_game();

    uint64_t last_step = sys_uptime();
    for (;;) {
        WinEvent ev;
        while (uwin_poll(&win, &ev) > 0) {
            if (ev.type == EV_CLOSE) { uwin_destroy(&win); return 0; }
            if (ev.type == EV_KEY) {
                uint32_t k = ev.key;
                if (k == 27 || k == 'q' || k == 'Q') { uwin_destroy(&win); return 0; }
                if (k == 'p' || k == 'P') paused = !paused;
                if (k == 'r' || k == 'R' || (dead && k == ' ')) reset_game();
                if ((k == KEY_UP    || k == 'w' || k == 'W') && dir != 2) next_dir = 0;
                if ((k == KEY_RIGHT || k == 'd' || k == 'D') && dir != 3) next_dir = 1;
                if ((k == KEY_DOWN  || k == 's' || k == 'S') && dir != 0) next_dir = 2;
                if ((k == KEY_LEFT  || k == 'a' || k == 'A') && dir != 1) next_dir = 3;
            }
        }

        uint64_t now = sys_uptime();
        uint64_t interval = (score >= 150) ? 75 : (uint64_t)(135 - (score / 5) * 2);
        if (!dead && !paused && now - last_step >= interval) {
            last_step = now;
            dir = next_dir;
            int nx = sx[0] + (dir == 1 ? 1 : (dir == 3 ? -1 : 0));
            int ny = sy[0] + (dir == 2 ? 1 : (dir == 0 ? -1 : 0));
            if (nx < 0 || ny < 0 || nx >= GRID_W || ny >= GRID_H) {
                dead = 1;
                sys_audio_beep(160, 120);
            } else {
                for (int i = 0; i < slen - 1; ++i) {
                    if (sx[i] == nx && sy[i] == ny) {
                        dead = 1;
                        sys_audio_beep(160, 120);
                        break;
                    }
                }
            }
            if (!dead) {
                int ate = (nx == fx && ny == fy);
                if (ate && slen < GRID_W * GRID_H) slen++;
                for (int i = slen - 1; i > 0; --i) { sx[i] = sx[i - 1]; sy[i] = sy[i - 1]; }
                sx[0] = nx; sy[0] = ny;
                if (ate) {
                    score += 10;
                    if (score > highscore) { highscore = score; save_hi(); }
                    sys_audio_beep(660, 35);
                    spawn_food();
                }
            }
        }

        uwin_clear(&win, 0x0B1220);
        uwin_rect(&win, 0, 0, WIN_W, HUD_H, 0x16243D);
        char hud[64];
        snprintf(hud, sizeof(hud), "SCORE:%d  BEST:%d  [WASD/Arrows]", score, highscore);
        uwin_text(&win, 8, 12, 0x38BDF8, 1, hud);

        /* Checkerboard playfield */
        for (int gy = 0; gy < GRID_H; ++gy) {
            for (int gx = 0; gx < GRID_W; ++gx) {
                uint32_t bg = ((gx + gy) & 1) ? 0x0F192B : 0x111E33;
                uwin_rect(&win, gx * CELL, HUD_H + gy * CELL, CELL, CELL, bg);
            }
        }

        /* Food */
        uwin_circle(&win, fx * CELL + CELL / 2, HUD_H + fy * CELL + CELL / 2, CELL / 2 - 2, 0xEF4444);

        /* Snake */
        for (int i = slen - 1; i >= 0; --i) {
            uint32_t col = (i == 0) ? 0x4ADE80 : 0x22C55E;
            uwin_rect(&win, sx[i] * CELL + 1, HUD_H + sy[i] * CELL + 1, CELL - 2, CELL - 2, col);
        }

        if (paused) {
            uwin_rect(&win, WIN_W / 2 - 70, WIN_H / 2 - 18, 140, 36, 0x1E293B);
            uwin_rect_outline(&win, WIN_W / 2 - 70, WIN_H / 2 - 18, 140, 36, 0xFBBF24);
            uwin_text(&win, WIN_W / 2 - 24, WIN_H / 2 - 4, 0xFBBF24, 1, "PAUSED");
        } else if (dead) {
            uwin_rect(&win, WIN_W / 2 - 110, WIN_H / 2 - 28, 220, 56, 0x1E293B);
            uwin_rect_outline(&win, WIN_W / 2 - 110, WIN_H / 2 - 28, 220, 56, 0xEF4444);
            uwin_text(&win, WIN_W / 2 - 44, WIN_H / 2 - 14, 0xEF4444, 1, "GAME OVER!");
            uwin_text(&win, WIN_W / 2 - 84, WIN_H / 2 + 6, 0xE2E8F0, 1, "Press SPACE/R to retry");
        }

        uwin_flush(&win);
        sys_sleep(20);
    }
}
