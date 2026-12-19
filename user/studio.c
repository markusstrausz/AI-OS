#include "libc.h"

#define WIN_W 680
#define WIN_H 396
#define RATE  22050
#define MAX_STEP_FRAMES 8192
#define N_STEPS 16

#define COL_BG      0x0B1220
#define COL_PANEL   0x121C30
#define COL_BORDER  0x2A3F5F
#define COL_TEXT    0xF1F5F9
#define COL_MUTED   0x94A3B8
#define COL_CYAN    0x38BDF8
#define COL_AMBER   0xFBBF24

static UWindow g_win;
static uint8_t g_grid[8][N_STEPS]; /* 8 tracks x 16 steps */
static int g_step = 0;
static int g_playing = 0;
static int g_bpm = 120;
static int g_wave = 0; /* 0=SQR, 1=SAW, 2=TRI */
static int g_preset = 0;
static int g_oct = 1; /* 0=-1oct, 1=normal, 2=+1oct */
static int g_running = 1;
static uint64_t g_last_step_ms = 0;
static uint32_t g_noise_seed = 0x13572468u;
static char g_status[80] = "16-Step Studio 2.0 | Space=Play | E=WAV | S=Save | L=Load";

static int16_t g_step_buf[MAX_STEP_FRAMES];

static const char *g_row_names[8] = {
    "C5 Lead", "A4 Lead", "G4 Lead", "E4 Lead",
    "C4 Lead", "A2 Bass", "Snare",   "Kick"
};
static const uint16_t g_row_freq[8] = { 523, 440, 392, 330, 262, 110, 0, 0 };
static const uint32_t g_row_col[8] = {
    0x38BDF8, 0x60A5FA, 0x818CF8, 0xA78BFA,
    0xC084FC, 0x4ADE80, 0xFBBF24, 0xF472B6
};

static uint32_t fast_rand(void)
{
    g_noise_seed = g_noise_seed * 1664525u + 1013904223u;
    return g_noise_seed;
}

static void load_preset(int id)
{
    static const uint8_t p0[8][8] = {
        {0,0,1,0, 0,0,1,0}, {0,0,0,0, 1,0,0,0}, {0,1,0,0, 0,1,0,0}, {0,0,0,1, 0,0,0,1},
        {1,0,0,0, 0,0,0,0}, {1,0,1,0, 1,0,1,0}, {0,0,1,0, 0,0,1,0}, {1,0,0,0, 1,0,0,1}
    };
    static const uint8_t p1[8][8] = {
        {1,0,0,0, 0,1,0,0}, {0,0,1,0, 0,0,1,0}, {0,0,0,1, 0,0,0,1}, {0,1,0,0, 1,0,0,0},
        {0,0,0,0, 0,0,0,0}, {1,1,0,1, 1,1,0,1}, {0,0,1,0, 0,0,1,1}, {1,0,0,0, 1,0,0,0}
    };
    static const uint8_t p2[8][8] = {
        {0,0,0,1, 0,0,1,0}, {0,0,0,0, 0,0,0,0}, {0,1,0,0, 0,1,0,1}, {1,0,0,0, 1,0,0,0},
        {0,0,1,0, 0,0,0,0}, {0,1,0,1, 0,1,0,1}, {0,0,1,0, 0,0,1,0}, {1,0,1,0, 1,0,1,0}
    };
    const uint8_t (*src)[8] = (id % 3 == 0) ? p0 : ((id % 3 == 1) ? p1 : p2);
    g_preset = id % 3;
    for (int r = 0; r < 8; ++r) {
        for (int c = 0; c < N_STEPS; ++c) {
            g_grid[r][c] = src[r][c & 7];
            if (c >= 8 && r == 0 && c == 14) g_grid[r][c] ^= 1u;
        }
    }
}

static uint32_t step_frame_count(void)
{
    uint32_t f = (uint32_t)((RATE * 15) / (g_bpm > 40 ? g_bpm : 120));
    if (f < 1024u) f = 1024u;
    if (f > MAX_STEP_FRAMES) f = MAX_STEP_FRAMES;
    return f;
}

static uint32_t scaled_freq(int r)
{
    uint32_t f = g_row_freq[r];
    if (f == 0u) return 0u;
    if (g_oct == 0) return f >> 1;
    if (g_oct == 2) return f << 1;
    return f;
}

static void synth_step(int col, int16_t *out, uint32_t nframes)
{
    for (uint32_t i = 0; i < nframes; ++i) {
        int32_t mix = 0;
        for (int r = 0; r < 6; ++r) {
            if (!g_grid[r][col]) continue;
            uint32_t f = scaled_freq(r);
            uint32_t per = (f > 0u) ? ((uint32_t)RATE / f) : 100u;
            if (per < 2u) per = 2u;
            uint32_t ph = i % per;
            int32_t val = 0;
            if (g_wave == 0) {
                val = (ph < per / 2u) ? 5500 : -5500;
            } else if (g_wave == 1) {
                val = (int32_t)((ph * 11000u) / per) - 5500;
            } else {
                uint32_t half = per / 2u;
                val = (ph < half)
                    ? (int32_t)((ph * 11000u) / half) - 5500
                    : 5500 - (int32_t)(((ph - half) * 11000u) / (per - half));
            }
            uint32_t env = 256u - (i * 200u) / nframes;
            mix += (val * (int32_t)env) >> 8;
        }
        if (g_grid[6][col] && i < (nframes * 3u) / 4u) {
            uint32_t env = 256u - (i * 256u) / ((nframes * 3u) / 4u);
            int32_t n = (int32_t)(fast_rand() & 0x3FFFu) - 8192;
            mix += (n * (int32_t)env) >> 8;
        }
        if (g_grid[7][col] && i < (nframes * 4u) / 5u) {
            uint32_t klen = (nframes * 4u) / 5u;
            uint32_t kf = 155u - (i * 107u) / klen;
            uint32_t kper = (uint32_t)RATE / (kf > 20u ? kf : 20u);
            uint32_t kph = i % (kper > 2u ? kper : 2u);
            int32_t ksig = (kph < kper / 2u) ? 9000 : -9000;
            uint32_t kenv = 256u - (i * 256u) / klen;
            mix += (ksig * (int32_t)kenv) >> 8;
        }
        if (mix > 32000) mix = 32000;
        if (mix < -32000) mix = -32000;
        out[i] = (int16_t)mix;
    }
}

static void wr_le16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v & 0xFFu); p[1] = (uint8_t)(v >> 8); }
static void wr_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu); p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);   p[3] = (uint8_t)(v >> 24);
}

static int export_wav_file(const char *path, uint32_t loops)
{
    uint32_t sf = step_frame_count();
    uint32_t tot_frames = sf * (uint32_t)N_STEPS * loops;
    uint32_t data_bytes = tot_frames * 2u;
    uint8_t hdr[44];
    memcpy(hdr + 0, "RIFF", 4); wr_le32(hdr + 4, 36u + data_bytes);
    memcpy(hdr + 8, "WAVEfmt ", 8); wr_le32(hdr + 16, 16u);
    wr_le16(hdr + 20, 1u); wr_le16(hdr + 22, 1u);
    wr_le32(hdr + 24, RATE); wr_le32(hdr + 28, RATE * 2u);
    wr_le16(hdr + 32, 2u); wr_le16(hdr + 34, 16u);
    memcpy(hdr + 36, "data", 4); wr_le32(hdr + 40, data_bytes);

    int fd = sys_open(path, O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0) return -1;
    sys_write(fd, hdr, 44);
    for (uint32_t l = 0; l < loops; ++l) {
        for (int s = 0; s < N_STEPS; ++s) {
            synth_step(s, g_step_buf, sf);
            sys_write(fd, g_step_buf, sf * 2u);
        }
    }
    sys_close(fd);
    return 0;
}

static void save_pattern(void)
{
    uint8_t buf[132];
    buf[0] = 'M'; buf[1] = 'S'; buf[2] = (uint8_t)g_bpm; buf[3] = (uint8_t)((g_wave << 4) | g_oct);
    for (int r = 0; r < 8; ++r)
        for (int c = 0; c < N_STEPS; ++c)
            buf[4 + r * N_STEPS + c] = g_grid[r][c];
    int ok1 = 0, ok2 = 0;
    int fd = sys_open("/home/pattern.seq", O_WRONLY | O_CREAT | O_TRUNC);
    if (fd >= 0) { sys_write(fd, buf, sizeof(buf)); sys_close(fd); ok1 = 1; }
    fd = sys_open("/disk/pattern.seq", O_WRONLY | O_CREAT | O_TRUNC);
    if (fd >= 0) { sys_write(fd, buf, sizeof(buf)); sys_close(fd); ok2 = 1; }
    snprintf(g_status, sizeof(g_status), "Pattern gespeichert (%s%s)",
             ok1 ? "/home" : "", ok2 ? "+/disk" : "");
}

static void load_pattern(void)
{
    const char *p = "/disk/pattern.seq";
    int fd = sys_open(p, O_RDONLY);
    if (fd < 0) { p = "/home/pattern.seq"; fd = sys_open(p, O_RDONLY); }
    if (fd < 0) { snprintf(g_status, sizeof(g_status), "Kein Pattern gefunden"); return; }
    uint8_t buf[132];
    if (sys_read(fd, buf, sizeof(buf)) == (int64_t)sizeof(buf) && buf[0] == 'M' && buf[1] == 'S') {
        g_bpm = buf[2] ? buf[2] : 120;
        g_wave = (buf[3] >> 4) % 3;
        g_oct  = (buf[3] & 0x0Fu) % 3;
        for (int r = 0; r < 8; ++r)
            for (int c = 0; c < N_STEPS; ++c)
                g_grid[r][c] = buf[4 + r * N_STEPS + c] ? 1u : 0u;
        snprintf(g_status, sizeof(g_status), "Pattern geladen: %s", p);
    }
    sys_close(fd);
}

static void do_export(void)
{
    int ok_home = export_wav_file("/home/beat.wav", 1u);
    int ok_disk = export_wav_file("/disk/beat.wav", 1u);
    if (ok_home == 0 && ok_disk == 0)
        snprintf(g_status, sizeof(g_status), "16-Step WAV exportiert: /home/beat.wav & /disk/beat.wav");
    else if (ok_home == 0)
        snprintf(g_status, sizeof(g_status), "16-Step WAV exportiert: /home/beat.wav");
    else
        snprintf(g_status, sizeof(g_status), "Export fehlgeschlagen");
}

typedef struct {
    int32_t x, y, w, h;
    const char *label;
    uint32_t bg, fg;
    int id;
} StudioBtn;

static const StudioBtn g_btns[10] = {
    {  14, 46,  64, 26, "Play",      0x166534, 0x4ADE80, 1 },
    {  82, 46,  52, 26, "Clear",     0x1E293B, 0xF87171, 2 },
    { 138, 46,  62, 26, "Preset",    0x1E293B, 0xA78BFA, 3 },
    { 204, 46,  40, 26, "BPM-",      0x1E293B, 0x38BDF8, 4 },
    { 248, 46,  40, 26, "BPM+",      0x1E293B, 0x38BDF8, 5 },
    { 292, 46,  54, 26, "Wave",      0x1E293B, 0xFBBF24, 6 },
    { 350, 46,  52, 26, "Oct",       0x1E293B, 0x2DD4BF, 8 },
    { 406, 46,  52, 26, "Save",      0x1E293B, 0x34D399, 9 },
    { 462, 46,  52, 26, "Load",      0x1E293B, 0x38BDF8, 10 },
    { 518, 46, 148, 26, "Export WAV",0x1D4ED8, 0xF8FAFC, 7 }
};

static void draw_ui(void)
{
    uwin_clear(&g_win, COL_BG);
    uwin_rect(&g_win, 8, 8, WIN_W - 16, 30, COL_PANEL);
    uwin_rect_outline(&g_win, 8, 8, WIN_W - 16, 30, COL_BORDER);
    uwin_text(&g_win, 16, 15, COL_CYAN, 1, "MariniOS Audio Studio 2.0 (16-Step)");

    static const char *wnames[3] = { "SQR", "SAW", "TRI" };
    static const char *onames[3] = { "-1Oct", "0Oct", "+1Oct" };
    char info[56];
    snprintf(info, sizeof(info), "%d BPM | %s | %s | P%d", g_bpm, wnames[g_wave], onames[g_oct], g_preset + 1);
    uwin_text(&g_win, 404, 15, COL_AMBER, 1, info);

    for (int i = 0; i < 10; ++i) {
        const StudioBtn *b = &g_btns[i];
        uint32_t bg = (b->id == 1 && g_playing) ? 0x7F1D1D : b->bg;
        uwin_rect(&g_win, b->x, b->y, b->w, b->h, bg);
        uwin_rect_outline(&g_win, b->x, b->y, b->w, b->h, b->fg);
        const char *lbl = (b->id == 1) ? (g_playing ? "Stop" : "Play") : b->label;
        uwin_text(&g_win, b->x + 5, b->y + 6, b->fg, 1, lbl);
    }

    int gx = 96, gy = 84, cw = 32, ch = 30, gap = 3;
    for (int c = 0; c < N_STEPS; ++c) {
        char snum[4];
        snprintf(snum, sizeof(snum), "%d", c + 1);
        uint32_t sc = (g_playing && c == g_step) ? COL_AMBER : COL_MUTED;
        uwin_text(&g_win, gx + c * (cw + gap) + 10, gy - 2, sc, 1, snum);
    }

    gy = 100;
    for (int r = 0; r < 8; ++r) {
        int ry = gy + r * (ch + gap);
        uwin_text(&g_win, 14, ry + 8, g_row_col[r], 1, g_row_names[r]);
        for (int c = 0; c < N_STEPS; ++c) {
            int rx = gx + c * (cw + gap);
            int active = g_grid[r][c];
            int cur = (g_playing && c == g_step);
            uint32_t bg = active ? g_row_col[r] : (((c / 4) & 1) ? 0x1A2844 : 0x131E33);
            uint32_t brd = cur ? COL_AMBER : (active ? 0xFFFFFF : COL_BORDER);
            uwin_rect(&g_win, rx, ry, cw, ch, bg);
            uwin_rect_outline(&g_win, rx, ry, cw, ch, brd);
            if (cur) uwin_rect_outline(&g_win, rx + 1, ry + 1, cw - 2, ch - 2, COL_AMBER);
        }
    }

    uwin_rect(&g_win, 8, WIN_H - 26, WIN_W - 16, 20, COL_PANEL);
    uwin_rect_outline(&g_win, 8, WIN_H - 26, WIN_W - 16, 20, COL_BORDER);
    uwin_text(&g_win, 14, WIN_H - 22, COL_TEXT, 1, g_status);
    uwin_flush(&g_win);
}

static void handle_click(int32_t mx, int32_t my)
{
    for (int i = 0; i < 10; ++i) {
        const StudioBtn *b = &g_btns[i];
        if (mx >= b->x && mx < b->x + b->w && my >= b->y && my < b->y + b->h) {
            if (b->id == 1) { g_playing = !g_playing; if (!g_playing) sys_audio_stop(); else g_last_step_ms = 0; }
            else if (b->id == 2) { memset(g_grid, 0, sizeof(g_grid)); snprintf(g_status, sizeof(g_status), "Pattern geloescht"); }
            else if (b->id == 3) { load_preset((g_preset + 1) % 3); snprintf(g_status, sizeof(g_status), "Preset %d geladen", g_preset + 1); }
            else if (b->id == 4) { if (g_bpm > 60) g_bpm -= 10; }
            else if (b->id == 5) { if (g_bpm < 200) g_bpm += 10; }
            else if (b->id == 6) { g_wave = (g_wave + 1) % 3; }
            else if (b->id == 7) { do_export(); }
            else if (b->id == 8) { g_oct = (g_oct + 1) % 3; }
            else if (b->id == 9) { save_pattern(); }
            else if (b->id == 10) { load_pattern(); }
            return;
        }
    }

    int gx = 96, gy = 100, cw = 32, ch = 30, gap = 3;
    for (int r = 0; r < 8; ++r) {
        int ry = gy + r * (ch + gap);
        for (int c = 0; c < N_STEPS; ++c) {
            int rx = gx + c * (cw + gap);
            if (mx >= rx && mx < rx + cw && my >= ry && my < ry + ch) {
                g_grid[r][c] ^= 1u;
                return;
            }
        }
    }
}

int main(void)
{
    if (uwin_open(&g_win, "MariniOS Audio Studio 2.0", WIN_W, WIN_H) < 0)
        return 1;
    load_preset(0);
    draw_ui();

    while (g_running) {
        int dirty = 0;
        WinEvent ev;
        while (uwin_poll(&g_win, &ev)) {
            if (ev.type == EV_CLOSE) {
                g_running = 0;
            } else if (ev.type == EV_KEY) {
                uint32_t k = ev.key;
                if (k == 'q' || k == 'Q' || k == 27) g_running = 0;
                else if (k == ' ') { g_playing = !g_playing; if (!g_playing) sys_audio_stop(); else g_last_step_ms = 0; dirty = 1; }
                else if (k == 'c' || k == 'C') { memset(g_grid, 0, sizeof(g_grid)); dirty = 1; }
                else if (k == 'p' || k == 'P') { load_preset((g_preset + 1) % 3); dirty = 1; }
                else if (k == 'w' || k == 'W') { g_wave = (g_wave + 1) % 3; dirty = 1; }
                else if (k == 'o' || k == 'O') { g_oct = (g_oct + 1) % 3; dirty = 1; }
                else if (k == 's' || k == 'S') { save_pattern(); dirty = 1; }
                else if (k == 'l' || k == 'L') { load_pattern(); dirty = 1; }
                else if (k == '+' || k == '=') { if (g_bpm < 200) g_bpm += 10; dirty = 1; }
                else if (k == '-') { if (g_bpm > 60) g_bpm -= 10; dirty = 1; }
                else if (k == 'e' || k == 'E') { do_export(); dirty = 1; }
            } else if (ev.type == EV_MOUSE && (ev.btn & 1u)) {
                handle_click(ev.x, ev.y);
                dirty = 1;
            }
        }

        if (g_playing) {
            uint64_t now = sys_uptime();
            uint64_t step_ms = (uint64_t)(15000 / (g_bpm > 40 ? g_bpm : 120));
            if (g_last_step_ms == 0 || (now - g_last_step_ms >= step_ms && !sys_audio_busy())) {
                g_last_step_ms = now;
                uint32_t nf = step_frame_count();
                synth_step(g_step, g_step_buf, nf);
                if (sys_audio_has_ac97()) {
                    sys_audio_pcm(g_step_buf, nf, RATE, 1);
                } else {
                    for (int r = 0; r < 6; ++r) {
                        if (g_grid[r][g_step]) { sys_audio_beep(scaled_freq(r), 40); break; }
                    }
                }
                g_step = (g_step + 1) % N_STEPS;
                dirty = 1;
            }
        }

        if (dirty) draw_ui();
        sys_sleep(18);
    }

    sys_audio_stop();
    uwin_destroy(&g_win);
    return 0;
}
