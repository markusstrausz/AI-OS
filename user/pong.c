#include "libc.h"

#define WIN_W 480
#define WIN_H 320
#define PAD_W 10
#define PAD_H 58
#define BALL_R 6

int main(int argc, char **argv)
{
    (void)argc; (void)argv;
    UWindow win;
    if (uwin_open(&win, "Pong (Ring 3)", WIN_W, WIN_H) != 0)
        return 1;

    float p1y = WIN_H / 2 - PAD_H / 2;
    float p2y = WIN_H / 2 - PAD_H / 2;
    float bx = WIN_W / 2, by = WIN_H / 2;
    float vx = 4.2f, vy = 2.6f;
    int s1 = 0, s2 = 0, two_player = 0, winner = 0;

    for (;;) {
        WinEvent ev;
        while (uwin_poll(&win, &ev) > 0) {
            if (ev.type == EV_CLOSE) { uwin_destroy(&win); return 0; }
            if (ev.type == EV_KEY) {
                uint32_t k = ev.key;
                if (k == 27 || k == 'q' || k == 'Q') { uwin_destroy(&win); return 0; }
                if (k == '2') two_player = !two_player;
                if (k == 'r' || k == 'R' || (winner && k == ' ')) {
                    s1 = s2 = winner = 0;
                    bx = WIN_W / 2; by = WIN_H / 2; vx = 4.2f; vy = 2.6f;
                }
                if (k == 'w' || k == 'W' || (!two_player && k == KEY_UP))   p1y -= 24;
                if (k == 's' || k == 'S' || (!two_player && k == KEY_DOWN)) p1y += 24;
                if (two_player && k == KEY_UP)   p2y -= 24;
                if (two_player && k == KEY_DOWN) p2y += 24;
            }
        }

        if (p1y < 28) p1y = 28;
        if (p1y > WIN_H - PAD_H - 6) p1y = WIN_H - PAD_H - 6;

        if (!two_player && !winner) {
            float target = by - PAD_H * 0.5f;
            if (p2y + 3 < target) p2y += 3.1f;
            else if (p2y - 3 > target) p2y -= 3.1f;
        }
        if (p2y < 28) p2y = 28;
        if (p2y > WIN_H - PAD_H - 6) p2y = WIN_H - PAD_H - 6;

        if (!winner) {
            bx += vx; by += vy;
            if (by - BALL_R < 28) { by = 28 + BALL_R; vy = -vy; sys_audio_beep(330, 15); }
            if (by + BALL_R > WIN_H - 4) { by = WIN_H - 4 - BALL_R; vy = -vy; sys_audio_beep(330, 15); }

            /* Left paddle */
            if (vx < 0 && bx - BALL_R <= 24 + PAD_W && bx >= 20 &&
                by >= p1y - 4 && by <= p1y + PAD_H + 4) {
                bx = 24 + PAD_W + BALL_R;
                vx = -vx * 1.05f;
                if (vx > 9.0f) vx = 9.0f;
                vy += ((by - (p1y + PAD_H * 0.5f)) / PAD_H) * 3.5f;
                sys_audio_beep(520, 22);
            }
            /* Right paddle */
            if (vx > 0 && bx + BALL_R >= WIN_W - 24 - PAD_W && bx <= WIN_W - 20 &&
                by >= p2y - 4 && by <= p2y + PAD_H + 4) {
                bx = WIN_W - 24 - PAD_W - BALL_R;
                vx = -vx * 1.05f;
                if (vx < -9.0f) vx = -9.0f;
                vy += ((by - (p2y + PAD_H * 0.5f)) / PAD_H) * 3.5f;
                sys_audio_beep(460, 22);
            }

            if (bx < 0) {
                s2++; sys_audio_beep(220, 80);
                bx = WIN_W / 2; by = WIN_H / 2; vx = 4.2f; vy = 2.4f;
                if (s2 >= 7) winner = 2;
            } else if (bx > WIN_W) {
                s1++; sys_audio_beep(740, 80);
                bx = WIN_W / 2; by = WIN_H / 2; vx = -4.2f; vy = -2.4f;
                if (s1 >= 7) winner = 1;
            }
        }

        uwin_clear(&win, 0x09101E);
        uwin_rect(&win, 0, 0, WIN_W, 24, 0x16243D);
        char hud[64];
        snprintf(hud, sizeof(hud), "P1:%d  vs  %s:%d   [W/S, 2=Mode, R=Reset]",
                 s1, two_player ? "P2" : "AI", s2);
        uwin_text(&win, 12, 8, 0x38BDF8, 1, hud);

        /* Center dashed net */
        for (int y = 32; y < WIN_H; y += 18)
            uwin_rect(&win, WIN_W / 2 - 2, y, 4, 10, 0x334155);

        uwin_rect(&win, 24, (int32_t)p1y, PAD_W, PAD_H, 0x34D399);
        uwin_rect(&win, WIN_W - 24 - PAD_W, (int32_t)p2y, PAD_W, PAD_H, 0xF472B6);
        uwin_circle(&win, (int32_t)bx, (int32_t)by, BALL_R, 0xFACC15);

        if (winner) {
            uwin_rect(&win, WIN_W / 2 - 105, WIN_H / 2 - 24, 210, 48, 0x1E293B);
            uwin_rect_outline(&win, WIN_W / 2 - 105, WIN_H / 2 - 24, 210, 48, 0x34D399);
            char msg[32];
            snprintf(msg, sizeof(msg), "%s WINS! (SPACE)", winner == 1 ? "PLAYER 1" : (two_player ? "PLAYER 2" : "AI"));
            uwin_text(&win, WIN_W / 2 - 72, WIN_H / 2 - 4, 0x34D399, 1, msg);
        }

        uwin_flush(&win);
        sys_sleep(18);
    }
}
