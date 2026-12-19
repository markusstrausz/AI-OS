#include "libc.h"

#define COLS 10
#define ROWS 20
#define CELL 20
#define SIDE 136
#define WIN_W (COLS * CELL + SIDE)
#define WIN_H (ROWS * CELL)

static const uint16_t SHAPES[7][4] = {
    { 0x0F00, 0x2222, 0x00F0, 0x4444 }, /* I */
    { 0x6600, 0x6600, 0x6600, 0x6600 }, /* O */
    { 0x0E40, 0x4C40, 0x4E00, 0x4640 }, /* T */
    { 0x06C0, 0x8C40, 0x6C00, 0x4620 }, /* S */
    { 0x0C60, 0x4C80, 0xC600, 0x2640 }, /* Z */
    { 0x0E20, 0x44C0, 0x8E00, 0x6440 }, /* J */
    { 0x0E80, 0xC440, 0x2E00, 0x4460 }  /* L */
};

static const uint32_t COLORS[8] = {
    0x0F172A, 0x38BDF8, 0xFACC15, 0xC084FC, 0x4ADE80, 0xEF4444, 0x3B82F6, 0xFB923C
};

static uint8_t board[ROWS][COLS];
static int cur_type, cur_rot, cur_x, cur_y, next_type;
static int score, lines_cleared, level, game_over, paused;

static int cell_at(int t, int r, int px, int py)
{
    uint16_t m = SHAPES[t][r & 3];
    int bit = 15 - (py * 4 + px);
    return (m >> bit) & 1;
}

static int fits(int t, int r, int bx, int by)
{
    for (int py = 0; py < 4; ++py) {
        for (int px = 0; px < 4; ++px) {
            if (!cell_at(t, r, px, py)) continue;
            int x = bx + px, y = by + py;
            if (x < 0 || x >= COLS || y >= ROWS) return 0;
            if (y >= 0 && board[y][x]) return 0;
        }
    }
    return 1;
}

static void spawn_piece(void)
{
    cur_type = next_type;
    next_type = (int)(sys_rand() % 7);
    cur_rot = 0; cur_x = 3; cur_y = -1;
    if (!fits(cur_type, cur_rot, cur_x, cur_y)) {
        game_over = 1;
        sys_audio_beep(150, 140);
    }
}

static void reset_tetris(void)
{
    memset(board, 0, sizeof(board));
    score = 0; lines_cleared = 0; level = 1; game_over = 0; paused = 0;
    next_type = (int)(sys_rand() % 7);
    spawn_piece();
}

static void lock_and_clear(void)
{
    for (int py = 0; py < 4; ++py) {
        for (int px = 0; px < 4; ++px) {
            if (cell_at(cur_type, cur_rot, px, py)) {
                int x = cur_x + px, y = cur_y + py;
                if (y >= 0 && y < ROWS && x >= 0 && x < COLS)
                    board[y][x] = (uint8_t)(cur_type + 1);
            }
        }
    }
    int cleared = 0;
    for (int y = ROWS - 1; y >= 0; --y) {
        int full = 1;
        for (int x = 0; x < COLS; ++x) if (!board[y][x]) { full = 0; break; }
        if (full) {
            cleared++;
            for (int yy = y; yy > 0; --yy)
                for (int x = 0; x < COLS; ++x) board[yy][x] = board[yy - 1][x];
            for (int x = 0; x < COLS; ++x) board[0][x] = 0;
            ++y;
        }
    }
    if (cleared > 0) {
        static const int pts[5] = {0, 100, 300, 500, 800};
        score += pts[cleared > 4 ? 4 : cleared] * level;
        lines_cleared += cleared;
        level = 1 + lines_cleared / 8;
        sys_audio_beep(523 + cleared * 110, 60);
    } else {
        sys_audio_beep(220, 20);
    }
    spawn_piece();
}

int main(int argc, char **argv)
{
    (void)argc; (void)argv;
    UWindow win;
    if (uwin_open(&win, "Tetris (Ring 3)", WIN_W, WIN_H) != 0)
        return 1;

    reset_tetris();
    uint64_t last_fall = sys_uptime();

    for (;;) {
        WinEvent ev;
        while (uwin_poll(&win, &ev) > 0) {
            if (ev.type == EV_CLOSE) { uwin_destroy(&win); return 0; }
            if (ev.type == EV_KEY) {
                uint32_t k = ev.key;
                if (k == 27 || k == 'q' || k == 'Q') { uwin_destroy(&win); return 0; }
                if (k == 'p' || k == 'P') paused = !paused;
                if (k == 'r' || k == 'R') reset_tetris();
                if (game_over || paused) continue;
                if ((k == KEY_LEFT || k == 'a' || k == 'A') && fits(cur_type, cur_rot, cur_x - 1, cur_y)) cur_x--;
                if ((k == KEY_RIGHT || k == 'd' || k == 'D') && fits(cur_type, cur_rot, cur_x + 1, cur_y)) cur_x++;
                if ((k == KEY_DOWN || k == 's' || k == 'S') && fits(cur_type, cur_rot, cur_x, cur_y + 1)) { cur_y++; score += 1; }
                if (k == KEY_UP || k == 'w' || k == 'W') {
                    int nr = (cur_rot + 1) & 3;
                    if (fits(cur_type, nr, cur_x, cur_y)) cur_rot = nr;
                    else if (fits(cur_type, nr, cur_x - 1, cur_y)) { cur_x--; cur_rot = nr; }
                    else if (fits(cur_type, nr, cur_x + 1, cur_y)) { cur_x++; cur_rot = nr; }
                }
                if (k == ' ') {
                    while (fits(cur_type, cur_rot, cur_x, cur_y + 1)) { cur_y++; score += 2; }
                    lock_and_clear();
                    last_fall = sys_uptime();
                }
            }
        }

        uint64_t now = sys_uptime();
        uint64_t step_ms = (level >= 10) ? 110 : (uint64_t)(520 - (level - 1) * 45);
        if (!game_over && !paused && now - last_fall >= step_ms) {
            last_fall = now;
            if (fits(cur_type, cur_rot, cur_x, cur_y + 1)) cur_y++;
            else lock_and_clear();
        }

        uwin_clear(&win, 0x0B1220);
        for (int y = 0; y < ROWS; ++y) {
            for (int x = 0; x < COLS; ++x) {
                uint8_t v = board[y][x];
                uwin_rect(&win, x * CELL, y * CELL, CELL - 1, CELL - 1, v ? COLORS[v] : 0x111C30);
            }
        }

        /* Ghost piece */
        if (!game_over) {
            int gy = cur_y;
            while (fits(cur_type, cur_rot, cur_x, gy + 1)) gy++;
            for (int py = 0; py < 4; ++py)
                for (int px = 0; px < 4; ++px)
                    if (cell_at(cur_type, cur_rot, px, py) && gy + py >= 0)
                        uwin_rect_outline(&win, (cur_x + px) * CELL + 1, (gy + py) * CELL + 1,
                                          CELL - 3, CELL - 3, 0x475569);
            for (int py = 0; py < 4; ++py)
                for (int px = 0; px < 4; ++px)
                    if (cell_at(cur_type, cur_rot, px, py) && cur_y + py >= 0)
                        uwin_rect(&win, (cur_x + px) * CELL, (cur_y + py) * CELL,
                                  CELL - 1, CELL - 1, COLORS[cur_type + 1]);
        }

        /* Sidebar */
        int sx0 = COLS * CELL + 10;
        uwin_rect(&win, COLS * CELL, 0, SIDE, WIN_H, 0x132036);
        uwin_text(&win, sx0, 14, 0x38BDF8, 1, "NEXT:");
        uwin_rect(&win, sx0, 28, 92, 68, 0x0B1220);
        for (int py = 0; py < 4; ++py)
            for (int px = 0; px < 4; ++px)
                if (cell_at(next_type, 0, px, py))
                    uwin_rect(&win, sx0 + 12 + px * 16, 36 + py * 14, 15, 13, COLORS[next_type + 1]);

        char buf[32];
        snprintf(buf, sizeof(buf), "SCORE: %d", score);
        uwin_text(&win, sx0, 118, 0xE2E8F0, 1, buf);
        snprintf(buf, sizeof(buf), "LINES: %d", lines_cleared);
        uwin_text(&win, sx0, 140, 0x34D399, 1, buf);
        snprintf(buf, sizeof(buf), "LEVEL: %d", level);
        uwin_text(&win, sx0, 162, 0xFBBF24, 1, buf);

        uwin_text(&win, sx0, 220, 0x94A3B8, 1, "Controls:");
        uwin_text(&win, sx0, 240, 0x94A3B8, 1, "Arrows/WASD");
        uwin_text(&win, sx0, 256, 0x94A3B8, 1, "Space: Drop");
        uwin_text(&win, sx0, 272, 0x94A3B8, 1, "P: Pause");
        uwin_text(&win, sx0, 288, 0x94A3B8, 1, "R: Restart");

        if (game_over) {
            uwin_rect(&win, 18, WIN_H / 2 - 26, COLS * CELL - 36, 52, 0x1E293B);
            uwin_rect_outline(&win, 18, WIN_H / 2 - 26, COLS * CELL - 36, 52, 0xEF4444);
            uwin_text(&win, 58, WIN_H / 2 - 12, 0xEF4444, 1, "GAME OVER");
            uwin_text(&win, 38, WIN_H / 2 + 8, 0xE2E8F0, 1, "Press R to retry");
        } else if (paused) {
            uwin_rect(&win, 34, WIN_H / 2 - 16, COLS * CELL - 68, 32, 0x1E293B);
            uwin_text(&win, 74, WIN_H / 2 - 4, 0xFBBF24, 1, "PAUSED");
        }

        uwin_flush(&win);
        sys_sleep(20);
    }
}
