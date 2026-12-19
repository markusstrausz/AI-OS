#include "libc.h"

#define WIN_W 460
#define WIN_H 340
#define B_ROWS 5
#define B_COLS 10
#define B_W 40
#define B_H 16
#define PAD_W 74
#define PAD_H 12

static uint8_t bricks[B_ROWS][B_COLS];
static const uint32_t ROW_COLS[B_ROWS] = { 0xEF4444, 0xFB923C, 0xFACC15, 0x4ADE80, 0x38BDF8 };

static float px, bx, by, vx, vy;
static int score, lives, won, lost;

static void reset_breakout(void)
{
    for (int r = 0; r < B_ROWS; ++r)
        for (int c = 0; c < B_COLS; ++c) bricks[r][c] = 1;
    px = WIN_W / 2 - PAD_W / 2;
    bx = WIN_W / 2; by = WIN_H - 60;
    vx = 3.2f; vy = -3.4f;
    score = 0; lives = 3; won = 0; lost = 0;
}

int main(int argc, char **argv)
{
    (void)argc; (void)argv;
    UWindow win;
    if (uwin_open(&win, "Breakout (Ring 3)", WIN_W, WIN_H) != 0)
        return 1;

    reset_breakout();

    for (;;) {
        WinEvent ev;
        while (uwin_poll(&win, &ev) > 0) {
            if (ev.type == EV_CLOSE) { uwin_destroy(&win); return 0; }
            if (ev.type == EV_KEY) {
                uint32_t k = ev.key;
                if (k == 27 || k == 'q' || k == 'Q') { uwin_destroy(&win); return 0; }
                if (k == 'r' || k == 'R' || ((won || lost) && k == ' ')) reset_breakout();
                if (k == KEY_LEFT  || k == 'a' || k == 'A') px -= 28;
                if (k == KEY_RIGHT || k == 'd' || k == 'D') px += 28;
            } else if (ev.type == EV_MOUSE) {
                px = (float)(ev.x - PAD_W / 2);
            }
        }

        if (px < 4) px = 4;
        if (px > WIN_W - PAD_W - 4) px = WIN_W - PAD_W - 4;

        if (!won && !lost) {
            bx += vx; by += vy;
            if (bx < 6) { bx = 6; vx = -vx; sys_audio_beep(300, 15); }
            if (bx > WIN_W - 6) { bx = WIN_W - 6; vx = -vx; sys_audio_beep(300, 15); }
            if (by < 30) { by = 30; vy = -vy; sys_audio_beep(300, 15); }

            /* Paddle bounce */
            if (vy > 0 && by + 5 >= WIN_H - 26 && by - 5 <= WIN_H - 26 + PAD_H &&
                bx >= px - 4 && bx <= px + PAD_W + 4) {
                by = WIN_H - 31;
                vy = -vy;
                vx = ((bx - (px + PAD_W * 0.5f)) / (PAD_W * 0.5f)) * 4.5f;
                if (fabs(vx) < 1.0) vx = (vx < 0) ? -1.4f : 1.4f;
                sys_audio_beep(480, 20);
            }

            /* Brick collision */
            int rem = 0;
            for (int r = 0; r < B_ROWS; ++r) {
                for (int c = 0; c < B_COLS; ++c) {
                    if (!bricks[r][c]) continue;
                    rem++;
                    int rx = 14 + c * (B_W + 3);
                    int ry = 42 + r * (B_H + 4);
                    if (bx + 5 >= rx && bx - 5 <= rx + B_W && by + 5 >= ry && by - 5 <= ry + B_H) {
                        bricks[r][c] = 0;
                        rem--;
                        vy = -vy;
                        score += (B_ROWS - r) * 10;
                        sys_audio_beep(580 + (B_ROWS - r) * 60, 22);
                        goto done_brick;
                    }
                }
            }
        done_brick:
            if (rem == 0) { won = 1; sys_audio_beep(880, 120); }

            if (by > WIN_H) {
                lives--;
                sys_audio_beep(170, 100);
                if (lives <= 0) lost = 1;
                else { bx = px + PAD_W * 0.5f; by = WIN_H - 44; vx = 3.0f; vy = -3.4f; }
            }
        }

        uwin_clear(&win, 0x0B1220);
        uwin_rect(&win, 0, 0, WIN_W, 26, 0x16243D);
        char hud[64];
        snprintf(hud, sizeof(hud), "SCORE:%d  LIVES:%d  [A/D, Arrows, Mouse]", score, lives);
        uwin_text(&win, 10, 9, 0x38BDF8, 1, hud);

        for (int r = 0; r < B_ROWS; ++r) {
            for (int c = 0; c < B_COLS; ++c) {
                if (!bricks[r][c]) continue;
                int rx = 14 + c * (B_W + 3);
                int ry = 42 + r * (B_H + 4);
                uwin_rect(&win, rx, ry, B_W, B_H, ROW_COLS[r]);
            }
        }

        uwin_rect(&win, (int32_t)px, WIN_H - 26, PAD_W, PAD_H, 0xE2E8F0);
        uwin_circle(&win, (int32_t)bx, (int32_t)by, 5, 0xFACC15);

        if (won || lost) {
            uwin_rect(&win, WIN_W / 2 - 105, WIN_H / 2 - 24, 210, 48, 0x1E293B);
            uwin_rect_outline(&win, WIN_W / 2 - 105, WIN_H / 2 - 24, 210, 48, won ? 0x4ADE80 : 0xEF4444);
            uwin_text(&win, WIN_W / 2 - 44, WIN_H / 2 - 12, won ? 0x4ADE80 : 0xEF4444, 1,
                      won ? "YOU WIN!" : "GAME OVER");
            uwin_text(&win, WIN_W / 2 - 76, WIN_H / 2 + 6, 0xE2E8F0, 1, "Press SPACE/R to retry");
        }

        uwin_flush(&win);
        sys_sleep(18);
    }
}
