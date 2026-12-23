#include "libc.h"

#define WIN_W 460
#define WIN_H 352
#define SYNTH_RATE 22050
#define CHUNK_FRAMES 3200 /* ~145 ms at 22050 Hz */

typedef enum {
    TRK_SYNTH_1 = 0,
    TRK_SYNTH_2,
    TRK_SYNTH_3,
    TRK_WAV
} TrackKind;

typedef struct {
    char      title[48];
    char      path[128];
    TrackKind kind;
    uint32_t  dur_sec;
} PlaylistItem;

#define MAX_PLAYLIST 16
static PlaylistItem g_list[MAX_PLAYLIST];
static int g_list_count = 0;
static int g_cur_idx = 0;

/* Loaded WAV state */
static int16_t *g_wav_pcm = 0;
static uint32_t g_wav_frames = 0;
static uint32_t g_wav_rate = 22050;
static uint32_t g_wav_ch = 1;

/* Playback state */
static int g_playing = 0;
static int g_paused = 0;
static int g_viz_wave = 0; /* 0 = spectrum bars, 1 = waveform */
static int g_volume = 80;
static uint32_t g_pos_frames = 0;
static uint32_t g_tot_frames = 1;
static uint32_t g_cur_rate = SYNTH_RATE;
static uint32_t g_cur_ch = 1;
static char g_status[64] = "Ready";

static int16_t g_chunk[CHUNK_FRAMES * 2];
static uint8_t g_bars[24];
static int16_t g_wave[128];

static uint16_t rd_le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int ends_with_ci(const char *s, const char *sfx)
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

static void scan_dir_wavs(const char *dir)
{
    static DirEntry ents[200];
    int n = sys_readdir(dir, ents, 200);
    for (int i = 0; i < n && g_list_count < MAX_PLAYLIST; ++i) {
        if (ents[i].type == 1 && ends_with_ci(ents[i].name, ".wav")) {
            PlaylistItem *it = &g_list[g_list_count++];
            snprintf(it->title, sizeof(it->title), "%s", ents[i].name);
            snprintf(it->path, sizeof(it->path), "%s/%s", dir, ents[i].name);
            it->kind = TRK_WAV;
            it->dur_sec = 0;
        }
    }
}

static void build_playlist(const char *arg_path)
{
    g_list_count = 0;
    if (arg_path && arg_path[0]) {
        PlaylistItem *it = &g_list[g_list_count++];
        const char *bn = strrchr(arg_path, '/');
        snprintf(it->title, sizeof(it->title), "%s", bn ? bn + 1 : arg_path);
        snprintf(it->path, sizeof(it->path), "%s", arg_path);
        it->kind = TRK_WAV;
        it->dur_sec = 0;
    }

    struct { const char *t; TrackKind k; uint32_t d; } builtins[3] = {
        { "Synthwave Arpeggio (Built-in)", TRK_SYNTH_1, 24 },
        { "8-Bit Arcade Quest (Built-in)", TRK_SYNTH_2, 24 },
        { "Cosmic Space Pad (Built-in)",   TRK_SYNTH_3, 24 }
    };
    for (int i = 0; i < 3 && g_list_count < MAX_PLAYLIST; ++i) {
        PlaylistItem *it = &g_list[g_list_count++];
        strcpy(it->title, builtins[i].t);
        it->path[0] = '\0';
        it->kind = builtins[i].k;
        it->dur_sec = builtins[i].d;
    }

    scan_dir_wavs("/home");
    scan_dir_wavs("/disk");
    scan_dir_wavs("/usb");
    scan_dir_wavs("/ramdisk");
}

static int load_wav_file(const char *path)
{
    if (g_wav_pcm) { free(g_wav_pcm); g_wav_pcm = 0; }
    g_wav_frames = 0;

    int fd = sys_open(path, O_RDONLY);
    if (fd < 0) return -1;

    size_t cap = 8192, len = 0;
    uint8_t *raw = (uint8_t *)malloc(cap);
    if (!raw) { sys_close(fd); return -1; }
    for (;;) {
        if (len + 1024 >= cap) {
            cap *= 2;
            uint8_t *nr = (uint8_t *)realloc(raw, cap);
            if (!nr) { free(raw); sys_close(fd); return -1; }
            raw = nr;
        }
        int64_t r = sys_read(fd, raw + len, 1024);
        if (r <= 0) break;
        len += (size_t)r;
    }
    sys_close(fd);

    if (len < 44 || memcmp(raw, "RIFF", 4) != 0 || memcmp(raw + 8, "WAVE", 4) != 0) {
        free(raw);
        return -2;
    }

    uint16_t fmt_tag = 0, ch = 0, bps = 0;
    uint32_t rate = 0;
    const uint8_t *data_ptr = 0;
    uint32_t data_sz = 0;

    size_t off = 12;
    while (off + 8 <= len) {
        const uint8_t *ck = raw + off;
        uint32_t csz = rd_le32(ck + 4);
        off += 8;
        if (off + csz > len) break;
        if (memcmp(ck, "fmt ", 4) == 0 && csz >= 16) {
            fmt_tag = rd_le16(raw + off);
            ch      = rd_le16(raw + off + 2);
            rate    = rd_le32(raw + off + 4);
            bps     = rd_le16(raw + off + 14);
        } else if (memcmp(ck, "data", 4) == 0) {
            data_ptr = raw + off;
            data_sz  = csz;
        }
        off += csz + (csz & 1u);
    }

    if (fmt_tag != 1 || !data_ptr || (ch != 1 && ch != 2) || (bps != 8 && bps != 16) || rate < 4000) {
        free(raw);
        return -3;
    }

    uint32_t bytes_per_frame = (uint32_t)ch * (bps / 8u);
    uint32_t frames = data_sz / bytes_per_frame;
    if (frames == 0) { free(raw); return -4; }

    g_wav_pcm = (int16_t *)malloc((size_t)frames * ch * sizeof(int16_t));
    if (!g_wav_pcm) { free(raw); return -5; }

    if (bps == 16) {
        memcpy(g_wav_pcm, data_ptr, (size_t)frames * ch * 2u);
    } else {
        for (uint32_t i = 0; i < frames * ch; ++i)
            g_wav_pcm[i] = (int16_t)(((int32_t)data_ptr[i] - 128) << 8);
    }

    g_wav_frames = frames;
    g_wav_rate   = rate;
    g_wav_ch     = ch;
    free(raw);
    return 0;
}

static void start_track(int idx)
{
    if (idx < 0 || idx >= g_list_count) return;
    sys_audio_stop();
    g_cur_idx = idx;
    g_pos_frames = 0;
    g_paused = 0;

    PlaylistItem *it = &g_list[idx];
    if (it->kind == TRK_WAV) {
        if (load_wav_file(it->path) == 0) {
            g_cur_rate   = g_wav_rate;
            g_cur_ch     = g_wav_ch;
            g_tot_frames = g_wav_frames;
            g_playing    = 1;
            snprintf(g_status, sizeof(g_status), "WAV %uHz %s", g_cur_rate, g_cur_ch == 2 ? "Stereo" : "Mono");
        } else {
            g_playing = 0;
            snprintf(g_status, sizeof(g_status), "WAV error: %s", it->title);
        }
    } else {
        g_cur_rate   = SYNTH_RATE;
        g_cur_ch     = 1;
        g_tot_frames = SYNTH_RATE * it->dur_sec;
        g_playing    = 1;
        snprintf(g_status, sizeof(g_status), "Synth %uHz", g_cur_rate);
    }
}

/* Synthesize polyphonic retro chiptune chunk */
static void synth_chunk(TrackKind kind, uint32_t start_f, uint32_t count, int16_t *out)
{
    static const float A_MINOR[8]  = { 220.0f, 261.63f, 329.63f, 440.0f, 523.25f, 440.0f, 329.63f, 261.63f };
    static const float ARCADE[16]  = { 330, 392, 523, 659, 523, 392, 440, 523, 587, 659, 784, 659, 587, 523, 440, 392 };
    static const float BASS_A[4]   = { 110.0f, 110.0f, 87.31f, 98.0f };
    static const float PAD_C[4][3] = {
        { 130.81f, 196.00f, 261.63f },
        { 110.00f, 164.81f, 220.00f },
        { 174.61f, 220.00f, 261.63f },
        { 196.00f, 246.94f, 293.66f }
    };

    for (uint32_t i = 0; i < count; ++i) {
        uint32_t f = start_f + i;
        double t = (double)f / (double)SYNTH_RATE;
        double mix = 0.0;

        if (kind == TRK_SYNTH_1) {
            uint32_t step = (f / 3200u); /* ~7 steps/sec */
            float lead_f = A_MINOR[step % 8u];
            float bass_f = BASS_A[(step / 4u) % 4u];
            double ph_l = fmod(t * lead_f, 1.0);
            double ph_b = fmod(t * bass_f, 1.0);
            double lead = (ph_l < 0.35) ? 0.32 : -0.32;
            double bass = (ph_b * 2.0 - 1.0) * 0.38;
            /* Simple kick on every 4th step */
            uint32_t in_step = f % 3200u;
            double kick = ((step % 4u) == 0 && in_step < 1100u)
                        ? sin(2.0 * 3.14159 * (110.0 - in_step * 0.06) * ((double)in_step / SYNTH_RATE)) * 0.45 * (1.0 - (double)in_step / 1100.0)
                        : 0.0;
            double env = 1.0 - 0.55 * ((double)in_step / 3200.0);
            mix = lead * env + bass + kick;
        } else if (kind == TRK_SYNTH_2) {
            uint32_t step = f / 2600u;
            float lf = ARCADE[step % 16u];
            float bf = ARCADE[(step / 2u) % 4u] * 0.25f;
            double ph_l = fmod(t * lf, 1.0);
            double ph_b = fmod(t * bf, 1.0);
            double sq = (ph_l < 0.5) ? 0.35 : -0.35;
            double tri = (ph_b < 0.5) ? (ph_b * 4.0 - 1.0) : (3.0 - ph_b * 4.0);
            uint32_t in_step = f % 2600u;
            double env = (in_step < 2200u) ? 1.0 : 0.2;
            mix = sq * env + tri * 0.30;
        } else {
            uint32_t chord = (f / (SYNTH_RATE * 3u)) % 4u;
            for (int c = 0; c < 3; ++c) {
                float fr = PAD_C[chord][c];
                mix += 0.22 * sin(2.0 * 3.14159265 * fr * t);
                mix += 0.10 * sin(2.0 * 3.14159265 * (fr * 1.004) * t);
            }
        }

        int32_t s = (int32_t)(mix * 11000.0);
        if (s > 32767) s = 32767;
        if (s < -32768) s = -32768;
        out[i] = (int16_t)s;
    }
}

static void update_visualizer(const int16_t *pcm, uint32_t frames, uint32_t ch)
{
    for (int i = 0; i < 128; ++i) {
        uint32_t idx = (uint32_t)i * frames / 128u;
        g_wave[i] = pcm[idx * ch];
    }
    for (int b = 0; b < 24; ++b) {
        uint32_t start = (uint32_t)b * frames / 24u;
        uint32_t end   = (uint32_t)(b + 1) * frames / 24u;
        int64_t acc = 0;
        int32_t prev = 0;
        int64_t diff_acc = 0;
        for (uint32_t i = start; i < end; ++i) {
            int32_t s = pcm[i * ch];
            acc += (s < 0) ? -s : s;
            diff_acc += (s > prev) ? (s - prev) : (prev - s);
            prev = s;
        }
        uint32_t n = (end > start) ? (end - start) : 1u;
        int64_t energy = ((b < 8) ? acc : diff_acc) / (int64_t)n;
        int val = (int)(energy * 100 / 12000);
        if (val > 100) val = 100;
        g_bars[b] = (uint8_t)((g_bars[b] + val * 2) / 3);
    }
}

static void feed_audio_chunk(void)
{
    if (!g_playing || g_paused) return;
    if (sys_audio_busy()) return;

    if (g_pos_frames >= g_tot_frames) {
        int next = (g_cur_idx + 1) % g_list_count;
        start_track(next);
        return;
    }

    uint32_t max_cf = (g_cur_rate * 160u) / 1000u;
    if (max_cf > CHUNK_FRAMES) max_cf = CHUNK_FRAMES;
    uint32_t rem = g_tot_frames - g_pos_frames;
    uint32_t cnt = (rem < max_cf) ? rem : max_cf;
    if (cnt == 0) return;

    const int16_t *src = g_chunk;
    PlaylistItem *it = &g_list[g_cur_idx];
    if (it->kind == TRK_WAV && g_wav_pcm) {
        src = g_wav_pcm + (size_t)g_pos_frames * g_cur_ch;
    } else {
        synth_chunk(it->kind, g_pos_frames, cnt, g_chunk);
    }

    update_visualizer(src, cnt, g_cur_ch);
    sys_audio_pcm(src, cnt, g_cur_rate, g_cur_ch);
    g_pos_frames += cnt;
}

static void draw_btn(UWindow *w, int32_t x, int32_t y, int32_t bw, int32_t bh,
                     const char *lbl, uint32_t bg, uint32_t bd)
{
    uwin_rect(w, x, y, bw, bh, bg);
    uwin_rect_outline(w, x, y, bw, bh, bd);
    int32_t tw = (int32_t)strlen(lbl) * 8;
    int32_t tx = x + (bw - tw) / 2;
    if (tx < x + 2) tx = x + 2;
    uwin_text(w, tx, y + (bh - 8) / 2, 0xE2E8F0, 1, lbl);
}

static int pt_in(int32_t px, int32_t py, int32_t rx, int32_t ry, int32_t rw, int32_t rh)
{
    return px >= rx && px < rx + rw && py >= ry && py < ry + rh;
}

int main(int argc, char **argv)
{
    UWindow win;
    if (uwin_open(&win, "MariniOS Media Player", WIN_W, WIN_H) != 0)
        return 1;

    build_playlist((argc >= 2) ? argv[1] : 0);
    sys_audio_set_vol((uint32_t)g_volume);
    if (argc >= 2) start_track(0);

    for (;;) {
        WinEvent ev;
        while (uwin_poll(&win, &ev) > 0) {
            if (ev.type == EV_CLOSE) { sys_audio_stop(); uwin_destroy(&win); return 0; }
            if (ev.type == EV_KEY) {
                uint32_t k = ev.key;
                if (k == 27 || k == 'q' || k == 'Q') { sys_audio_stop(); uwin_destroy(&win); return 0; }
                if (k == ' ') {
                    if (!g_playing) start_track(g_cur_idx);
                    else { g_paused = !g_paused; if (g_paused) sys_audio_stop(); }
                } else if (k == 'n' || k == 'N' || k == KEY_RIGHT) {
                    start_track((g_cur_idx + 1) % g_list_count);
                } else if (k == 'p' || k == 'P' || k == KEY_LEFT) {
                    start_track((g_cur_idx + g_list_count - 1) % g_list_count);
                } else if (k == 'v' || k == 'V') {
                    g_viz_wave = !g_viz_wave;
                } else if (k == KEY_UP && g_volume < 100) {
                    g_volume += 10; if (g_volume > 100) g_volume = 100;
                    sys_audio_set_vol((uint32_t)g_volume);
                } else if (k == KEY_DOWN && g_volume > 0) {
                    g_volume -= 10; if (g_volume < 0) g_volume = 0;
                    sys_audio_set_vol((uint32_t)g_volume);
                }
            } else if (ev.type == EV_MOUSE) {
                int32_t mx = ev.x, my = ev.y;
                /* Seek bar */
                if (pt_in(mx, my, 14, 152, WIN_W - 28, 16) && g_tot_frames > 0) {
                    uint32_t frac = (uint32_t)(mx - 14);
                    g_pos_frames = (uint32_t)(((uint64_t)frac * g_tot_frames) / (uint32_t)(WIN_W - 28));
                    sys_audio_stop();
                }
                /* Buttons */
                int32_t by = 176;
                if (pt_in(mx, my, 14, by, 54, 26)) {
                    start_track((g_cur_idx + g_list_count - 1) % g_list_count);
                } else if (pt_in(mx, my, 74, by, 76, 26)) {
                    if (!g_playing) start_track(g_cur_idx);
                    else { g_paused = !g_paused; if (g_paused) sys_audio_stop(); }
                } else if (pt_in(mx, my, 156, by, 54, 26)) {
                    g_playing = 0; g_paused = 0; g_pos_frames = 0; sys_audio_stop();
                    memset(g_bars, 0, sizeof(g_bars));
                } else if (pt_in(mx, my, 216, by, 54, 26)) {
                    start_track((g_cur_idx + 1) % g_list_count);
                } else if (pt_in(mx, my, 276, by, 74, 26)) {
                    g_viz_wave = !g_viz_wave;
                } else if (pt_in(mx, my, 356, by + 4, 90, 18)) {
                    g_volume = (mx - 356) * 100 / 90;
                    if (g_volume < 0) g_volume = 0; if (g_volume > 100) g_volume = 100;
                    sys_audio_set_vol((uint32_t)g_volume);
                }
                /* Playlist items */
                int32_t py0 = 228;
                for (int i = 0; i < g_list_count && i < 6; ++i) {
                    if (pt_in(mx, my, 14, py0 + i * 19, WIN_W - 28, 18)) {
                        start_track(i);
                        break;
                    }
                }
            }
        }

        feed_audio_chunk();
        if (!g_playing || g_paused) {
            for (int b = 0; b < 24; ++b)
                if (g_bars[b] > 2) g_bars[b] -= 2; else g_bars[b] = 0;
        }

        uwin_clear(&win, 0x0B1220);

        /* Top LCD box */
        uwin_rect(&win, 14, 10, WIN_W - 28, 52, 0x071426);
        uwin_rect_outline(&win, 14, 10, WIN_W - 28, 52, 0x1E3A5F);

        const char *tname = (g_list_count > 0) ? g_list[g_cur_idx].title : "No tracks";
        uwin_text(&win, 22, 18, 0x38BDF8, 1, tname);

        uint32_t el_s  = g_cur_rate ? (g_pos_frames / g_cur_rate) : 0;
        uint32_t tot_s = g_cur_rate ? (g_tot_frames / g_cur_rate) : 0;
        char info[80];
        snprintf(info, sizeof(info), "%s | %02u:%02u / %02u:%02u | %s | %s",
                 g_playing ? (g_paused ? "PAUSED" : "PLAYING") : "STOPPED",
                 el_s / 60, el_s % 60, tot_s / 60, tot_s % 60,
                 g_status, sys_audio_has_ac97() ? "AC97" : "NoAC97");
        uwin_text(&win, 22, 38, g_playing && !g_paused ? 0x4ADE80 : 0x94A3B8, 1, info);

        /* Visualizer */
        uwin_rect(&win, 14, 68, WIN_W - 28, 76, 0x09101E);
        uwin_rect_outline(&win, 14, 68, WIN_W - 28, 76, 0x1E3A5F);
        if (!g_viz_wave) {
            int bw = (WIN_W - 36) / 24;
            for (int b = 0; b < 24; ++b) {
                int bh = (g_bars[b] * 66) / 100;
                if (bh < 2) bh = 2;
                uint32_t col = (bh > 46) ? 0xEF4444 : ((bh > 26) ? 0xFACC15 : 0x38BDF8);
                uwin_rect(&win, 18 + b * bw, 140 - bh, bw - 3, bh, col);
            }
        } else {
            int mid = 106;
            for (int i = 0; i < 128; ++i) {
                int x = 18 + (i * (WIN_W - 36)) / 128;
                int y = mid + (g_wave[i] * 32) / 32768;
                if (y < 72) y = 72; if (y > 140) y = 140;
                uwin_rect(&win, x, y, 3, 3, 0x4ADE80);
            }
        }

        /* Seek bar */
        uwin_rect(&win, 14, 152, WIN_W - 28, 14, 0x132036);
        uwin_rect_outline(&win, 14, 152, WIN_W - 28, 14, 0x2A3F5F);
        if (g_tot_frames > 0) {
            int pw = (int)(((uint64_t)g_pos_frames * (uint64_t)(WIN_W - 32)) / g_tot_frames);
            if (pw > 0) uwin_rect(&win, 16, 154, pw, 10, 0x38BDF8);
        }

        /* Transport + Volume */
        int32_t by = 176;
        draw_btn(&win, 14,  by, 54, 26, "|<", 0x1E3A5F, 0x38BDF8);
        draw_btn(&win, 74,  by, 76, 26, (g_playing && !g_paused) ? "Pause" : "Play", 0x1D4ED8, 0x38BDF8);
        draw_btn(&win, 156, by, 54, 26, "Stop", 0x1E3A5F, 0xEF4444);
        draw_btn(&win, 216, by, 54, 26, ">|", 0x1E3A5F, 0x38BDF8);
        draw_btn(&win, 276, by, 74, 26, g_viz_wave ? "Wave" : "Bars", 0x1E3A5F, 0xC084FC);

        uwin_rect(&win, 356, by + 5, 90, 16, 0x132036);
        uwin_rect_outline(&win, 356, by + 5, 90, 16, 0x2A3F5F);
        int vw = (g_volume * 86) / 100;
        if (vw > 0) uwin_rect(&win, 358, by + 7, vw, 12, 0x34D399);
        char vstr[16]; snprintf(vstr, sizeof(vstr), "VOL %d%%", g_volume);
        uwin_text(&win, 372, by + 9, 0x0B1220, 1, vstr);

        /* Playlist */
        uwin_text(&win, 14, 212, 0x94A3B8, 1, "Playlist (Click track or press Space/N/P):");
        int32_t py0 = 228;
        uwin_rect(&win, 14, py0 - 2, WIN_W - 28, 118, 0x0E1729);
        uwin_rect_outline(&win, 14, py0 - 2, WIN_W - 28, 118, 0x1E3A5F);
        for (int i = 0; i < g_list_count && i < 6; ++i) {
            int sel = (i == g_cur_idx);
            if (sel) uwin_rect(&win, 16, py0 + i * 19, WIN_W - 32, 18, 0x1E3A5F);
            char row[64];
            snprintf(row, sizeof(row), "%s %d. %s", sel ? ">" : " ", i + 1, g_list[i].title);
            uwin_text(&win, 20, py0 + i * 19 + 5, sel ? 0x4ADE80 : 0xE2E8F0, 1, row);
        }

        uwin_flush(&win);
        sys_sleep(20);
    }
}
