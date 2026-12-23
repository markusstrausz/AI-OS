#include "fb.h"
#include "font8x8.h"
#include "io.h"
#include "pci.h"
#include "ps2.h"
#include "serial.h"
#include "../fs/fat32.h"
#include "../fs/vfs.h"
#include "../lib/kstring.h"
#include "../mm/heap.h"
#include "../mm/pmm.h"
#include "../mm/vmm.h"
#include <stdarg.h>

#define CURSOR_W 16
#define CURSOR_H 16

static struct limine_framebuffer *g_fb = 0;
static uint8_t *g_backbuf = 0;
static uint64_t g_backbuf_phys = 0;
static size_t   g_backbuf_pages = 0;
static uint8_t *g_wallbuf = 0;
static uint64_t g_wall_phys = 0;
static size_t   g_wall_pages = 0;
static uint32_t g_wall_w = 0;
static uint32_t g_wall_h = 0;
static int      g_wall_theme = -1;
static volatile uint32_t g_mode_gen = 0;
static int      g_bga_checked = 0;
static int      g_bga_ok = 0;
static uint64_t g_bga_lfb_phys = 0;
static uint32_t g_fg = 0xFFE6EDF3;
static uint32_t g_bg = 0xFF0D1117;
static uint32_t g_cursor_col = 0;
static uint32_t g_cursor_row = 0;
static uint32_t g_max_cols = 80;
static uint32_t g_max_rows = 25;
static uint32_t g_scale = 2;

/* Legacy non-backbuffered cursor backing store */
static int g_mouse_visible = 0;
static int32_t g_mouse_px = 0;
static int32_t g_mouse_py = 0;
static uint32_t g_cursor_saved[CURSOR_H][CURSOR_W];
static int      g_cur_lfb_valid = 0;
static int32_t  g_cur_lfb_x = 0;
static int32_t  g_cur_lfb_y = 0;
static uint32_t g_cur_scene_save[CURSOR_H][CURSOR_W];

static int      g_clip_on = 0;
static int32_t  g_clip_x0 = 0, g_clip_y0 = 0, g_clip_x1 = 0, g_clip_y1 = 0;

/* 0 = transparent, 1 = dark outline, 2 = white fill */
static const uint8_t arrow_sprite[CURSOR_H][12] = {
    {1,0,0,0,0,0,0,0,0,0,0,0},
    {1,1,0,0,0,0,0,0,0,0,0,0},
    {1,2,1,0,0,0,0,0,0,0,0,0},
    {1,2,2,1,0,0,0,0,0,0,0,0},
    {1,2,2,2,1,0,0,0,0,0,0,0},
    {1,2,2,2,2,1,0,0,0,0,0,0},
    {1,2,2,2,2,2,1,0,0,0,0,0},
    {1,2,2,2,2,2,2,1,0,0,0,0},
    {1,2,2,2,2,2,2,2,1,0,0,0},
    {1,2,2,2,2,2,2,2,2,1,0,0},
    {1,2,2,2,2,2,1,1,1,1,1,0},
    {1,2,2,1,2,2,1,0,0,0,0,0},
    {1,2,1,0,1,2,2,1,0,0,0,0},
    {1,1,0,0,1,2,2,1,0,0,0,0},
    {1,0,0,0,0,1,2,1,0,0,0,0},
    {0,0,0,0,0,0,1,0,0,0,0,0}
};

static uint8_t g_sprites[5][CURSOR_H][CURSOR_W];
static int g_sprites_ready = 0, g_cursor_kind = 0;

static int double_arrow(int kind, int r, int c) /* the white part */
{
    if (r < 2 || c < 2 || r > 13 || c > 13) return 0;
    if (kind == 2) { int t = r; r = c; c = t; }
    if (kind == 4) c = 15 - c;
    if (kind <= 2) {
        int d = r > 7 ? r - 7 : 7 - r, e = c <= 7 ? c - 2 : 13 - c;
        return d == 0 || (e <= 3 && d <= e);
    }
    return r == c || (r + c <= 8) || (r + c >= 22);
}

static void build_sprites(void)
{
    for (int r = 0; r < CURSOR_H; ++r)
        for (int c = 0; c < 12; ++c) g_sprites[0][r][c] = arrow_sprite[r][c];
    for (int k = 1; k < 5; ++k)
        for (int r = 0; r < CURSOR_H; ++r)
            for (int c = 0; c < CURSOR_W; ++c) {
                int v = double_arrow(k, r, c) ? 2 : 0;
                for (int d = 0; d < 9 && !v; ++d)
                    if (double_arrow(k, r + d / 3 - 1, c + d % 3 - 1)) v = 1;
                g_sprites[k][r][c] = (uint8_t)v;
            }
    g_sprites_ready = 1;
}

#define mouse_sprite g_sprites[g_cursor_kind]

void fb_set_cursor(int kind) { g_cursor_kind = kind >= 0 && kind < 5 ? kind : 0; }

static inline uint32_t encode_color(uint32_t argb)
{
    if (!g_fb)
        return argb;
    uint32_t r = (argb >> 16) & 0xFF;
    uint32_t g = (argb >> 8) & 0xFF;
    uint32_t b = argb & 0xFF;
    if (g_fb->red_mask_size == 8 && g_fb->green_mask_size == 8 && g_fb->blue_mask_size == 8) {
        return (r << g_fb->red_mask_shift)
             | (g << g_fb->green_mask_shift)
             | (b << g_fb->blue_mask_shift);
    }
    return argb;
}

static inline uint8_t *draw_target(void)
{
    return g_backbuf ? g_backbuf : (uint8_t *)g_fb->address;
}

static inline uint32_t get_pixel_raw(uint32_t x, uint32_t y)
{
    if (!g_fb || x >= g_fb->width || y >= g_fb->height)
        return 0;
    volatile uint32_t *row = (volatile uint32_t *)(draw_target() + (size_t)y * g_fb->pitch);
    return row[x];
}

static inline void put_pixel_raw(uint32_t x, uint32_t y, uint32_t encoded)
{
    if (!g_fb || x >= g_fb->width || y >= g_fb->height)
        return;
    if (g_clip_on) {
        int32_t ix = (int32_t)x, iy = (int32_t)y;
        if (ix < g_clip_x0 || ix >= g_clip_x1 || iy < g_clip_y0 || iy >= g_clip_y1)
            return;
    }
    volatile uint32_t *row = (volatile uint32_t *)(draw_target() + (size_t)y * g_fb->pitch);
    row[x] = encoded;
}

void fb_set_clip(int32_t x, int32_t y, int32_t w, int32_t h)
{
    if (!g_fb || w <= 0 || h <= 0) {
        g_clip_on = 1;
        g_clip_x0 = 0; g_clip_y0 = 0; g_clip_x1 = 0; g_clip_y1 = 0;
        return;
    }
    int32_t x0 = (x < 0) ? 0 : x;
    int32_t y0 = (y < 0) ? 0 : y;
    int32_t x1 = (x + w > (int32_t)g_fb->width)  ? (int32_t)g_fb->width  : (x + w);
    int32_t y1 = (y + h > (int32_t)g_fb->height) ? (int32_t)g_fb->height : (y + h);
    if (x1 < x0) x1 = x0;
    if (y1 < y0) y1 = y0;
    g_clip_x0 = x0; g_clip_y0 = y0; g_clip_x1 = x1; g_clip_y1 = y1;
    g_clip_on = 1;
}

void fb_clear_clip(void)
{
    g_clip_on = 0;
}

int fb_enable_backbuffer(void)
{
    if (!g_fb || g_backbuf)
        return g_backbuf ? 0 : -1;
    size_t bytes = (size_t)g_fb->height * g_fb->pitch;
    size_t pages = (bytes + PAGE_SIZE - 1) / PAGE_SIZE;
    uint64_t phys = pmm_alloc_pages(pages);
    if (!phys)
        return -1;
    g_backbuf_phys  = phys;
    g_backbuf_pages = pages;
    g_backbuf       = (uint8_t *)(uintptr_t)phys_to_virt(phys);
    kmemcpy(g_backbuf, g_fb->address, bytes);
    return 0;
}

#define VBE_DISPI_IOPORT_INDEX 0x01CEu
#define VBE_DISPI_IOPORT_DATA  0x01CFu
#define VBE_DISPI_INDEX_ID     0x0u
#define VBE_DISPI_INDEX_XRES   0x1u
#define VBE_DISPI_INDEX_YRES   0x2u
#define VBE_DISPI_INDEX_BPP    0x3u
#define VBE_DISPI_INDEX_ENABLE 0x4u
#define VBE_DISPI_INDEX_VW     0x6u
#define VBE_DISPI_INDEX_VH     0x7u
#define VBE_DISPI_INDEX_XOFF   0x8u
#define VBE_DISPI_INDEX_YOFF   0x9u

static void bga_write(uint16_t idx, uint16_t val)
{
    outw(VBE_DISPI_IOPORT_INDEX, idx);
    outw(VBE_DISPI_IOPORT_DATA, val);
}

static uint16_t bga_read(uint16_t idx)
{
    outw(VBE_DISPI_IOPORT_INDEX, idx);
    return inw(VBE_DISPI_IOPORT_DATA);
}

int fb_can_resize(void)
{
    if (!g_fb)
        return 0;
    if (g_bga_checked)
        return g_bga_ok;
    g_bga_checked = 1;
    g_bga_ok = 0;

    uint16_t id = bga_read(VBE_DISPI_INDEX_ID);
    if ((id & 0xFFF0u) != 0xB0C0u)
        return 0;

    const PciDevice *vga = pci_find_class(0x03, 0x00, -1);
    if (!vga)
        return 0;
    uint64_t bar0 = pci_get_bar(vga, 0, 0);
    if (!bar0)
        return 0;

    g_bga_lfb_phys = bar0;
    g_bga_ok = 1;
    return 1;
}

uint32_t fb_mode_gen(void)
{
    return g_mode_gen;
}

int fb_set_mode(uint32_t width, uint32_t height, int persist)
{
    if (!g_fb)
        return -1;
    if (width < 640 || width > 1920 || (width & 7u) != 0 || height < 480 || height > 1200)
        return -2;
    if (!fb_can_resize())
        return -3;

    if (g_fb->width == width && g_fb->height == height)
        return 0;

    size_t bytes = (size_t)width * (size_t)height * 4u;
    size_t pages = (bytes + PAGE_SIZE - 1) / PAGE_SIZE;

    uint64_t lfb_virt = vmm_map_mmio(g_bga_lfb_phys, bytes);
    if (!lfb_virt)
        return -4;

    uint8_t *new_bb = 0;
    uint64_t new_bb_phys = 0;
    if (g_backbuf) {
        new_bb_phys = pmm_alloc_pages(pages);
        if (!new_bb_phys)
            return -5;
        new_bb = (uint8_t *)(uintptr_t)phys_to_virt(new_bb_phys);
    }

    bga_write(VBE_DISPI_INDEX_ENABLE, 0x00u);
    bga_write(VBE_DISPI_INDEX_XRES, (uint16_t)width);
    bga_write(VBE_DISPI_INDEX_YRES, (uint16_t)height);
    bga_write(VBE_DISPI_INDEX_BPP, 32u);
    bga_write(VBE_DISPI_INDEX_VW, (uint16_t)width);
    bga_write(VBE_DISPI_INDEX_VH, (uint16_t)height);
    bga_write(VBE_DISPI_INDEX_XOFF, 0u);
    bga_write(VBE_DISPI_INDEX_YOFF, 0u);
    bga_write(VBE_DISPI_INDEX_ENABLE, 0x41u); /* ENABLED | LFB_ENABLED */

    if (g_backbuf) {
        uint64_t old_phys = g_backbuf_phys;
        size_t   old_pages = g_backbuf_pages;
        g_backbuf = new_bb;
        g_backbuf_phys = new_bb_phys;
        g_backbuf_pages = pages;
        if (old_phys && old_pages)
            pmm_free_pages(old_phys, old_pages);
    }

    g_fb->address = (void *)(uintptr_t)lfb_virt;
    g_fb->width   = width;
    g_fb->height  = height;
    g_fb->pitch   = (uint64_t)width * 4ULL;
    g_fb->bpp     = 32;
    g_fb->red_mask_size   = 8; g_fb->red_mask_shift   = 16;
    g_fb->green_mask_size = 8; g_fb->green_mask_shift = 8;
    g_fb->blue_mask_size  = 8; g_fb->blue_mask_shift  = 0;

    g_max_cols = width / (8 * g_scale);
    g_max_rows = height / (9 * g_scale);
    if (g_max_cols == 0) g_max_cols = 80;
    if (g_max_rows == 0) g_max_rows = 25;

    ps2_set_bounds((int32_t)width, (int32_t)height);
    g_cur_lfb_valid = 0;
    ++g_mode_gen;

    if (persist && fat32_is_mounted()) {
        char cfg[32];
        ksnprintf(cfg, sizeof(cfg), "%ux%u\n", width, height);
        (void)fat32_write_file("/display.cfg", cfg, kstrlen(cfg));
    }

    serial_printf("[DISP] Resolution switched live to %ux%ux32 (LFB=0x%llx)\n",
                  width, height, (unsigned long long)g_bga_lfb_phys);
    return 0;
}

void fb_load_saved_mode(void)
{
    if (!fat32_is_mounted() || !fb_can_resize())
        return;
    uint8_t *buf = 0;
    size_t sz = 0;
    if (fat32_read_file("/display.cfg", &buf, &sz) != 0 || !buf)
        return;
    uint32_t w = 0, h = 0;
    const char *p = (const char *)buf;
    while (*p >= '0' && *p <= '9') { w = w * 10u + (uint32_t)(*p - '0'); ++p; }
    if (*p == 'x' || *p == 'X') {
        ++p;
        while (*p >= '0' && *p <= '9') { h = h * 10u + (uint32_t)(*p - '0'); ++p; }
    }
    kfree(buf);
    if (w >= 640 && h >= 480)
        (void)fb_set_mode(w, h, 0);
}

void fb_present(void)
{
    if (!g_fb || !g_backbuf)
        return;
    size_t qwords = ((size_t)g_fb->height * g_fb->pitch) / 8;
    void *dst = (void *)g_fb->address;
    const void *src = (const void *)g_backbuf;
    __asm__ volatile("rep movsq" : "+D"(dst), "+S"(src), "+c"(qwords) : : "memory");
    g_cur_lfb_valid = 0;
}

void fb_present_rect(int32_t x, int32_t y, int32_t w, int32_t h)
{
    if (!g_fb || !g_backbuf || w <= 0 || h <= 0)
        return;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x >= (int32_t)g_fb->width || y >= (int32_t)g_fb->height) return;
    if (x + w > (int32_t)g_fb->width)  w = (int32_t)g_fb->width - x;
    if (y + h > (int32_t)g_fb->height) h = (int32_t)g_fb->height - y;
    if (w <= 0 || h <= 0) return;

    uint8_t *lfb = (uint8_t *)g_fb->address;
    for (int32_t r = 0; r < h; ++r) {
        size_t off = (size_t)(y + r) * g_fb->pitch + (size_t)x * 4u;
        kmemcpy(lfb + off, g_backbuf + off, (size_t)w * 4u);
    }
}

void fb_present_with_cursor(int32_t mx, int32_t my)
{
    if (!g_fb || !g_backbuf)
        return;
    if (!g_sprites_ready) build_sprites();
    if (g_cursor_kind) { mx -= 7; my -= 7; } /* the arrows point from their middle */
    uint32_t outline = encode_color(0xFF000000);
    uint32_t fill    = encode_color(0xFFFFFFFF);
    for (int r = 0; r < CURSOR_H; ++r) {
        for (int c = 0; c < CURSOR_W; ++c) {
            int32_t px = mx + c, py = my + r;
            if (px >= 0 && py >= 0 && (uint64_t)px < g_fb->width && (uint64_t)py < g_fb->height) {
                g_cur_scene_save[r][c] = get_pixel_raw((uint32_t)px, (uint32_t)py);
                uint8_t s = mouse_sprite[r][c];
                if (s != 0)
                    put_pixel_raw((uint32_t)px, (uint32_t)py, (s == 1) ? outline : fill);
            }
        }
    }
    fb_present();
    for (int r = 0; r < CURSOR_H; ++r) {
        for (int c = 0; c < CURSOR_W; ++c) {
            int32_t px = mx + c, py = my + r;
            if (px >= 0 && py >= 0 && (uint64_t)px < g_fb->width && (uint64_t)py < g_fb->height)
                put_pixel_raw((uint32_t)px, (uint32_t)py, g_cur_scene_save[r][c]);
        }
    }
    g_cur_lfb_x = mx;
    g_cur_lfb_y = my;
    g_cur_lfb_valid = 1;
}

void fb_present_cursor_move(int32_t mx, int32_t my)
{
    if (!g_fb || !g_backbuf)
        return;
    if (!g_cur_lfb_valid) {
        fb_present_with_cursor(mx, my);
        return;
    }
    if (!g_sprites_ready) build_sprites();
    if (g_cursor_kind) { mx -= 7; my -= 7; } /* the arrows point from their middle */
    if (g_cur_lfb_x == mx && g_cur_lfb_y == my)
        return;

    /* 1. Restore old cursor rectangle directly from pristine g_backbuf -> LFB */
    fb_present_rect(g_cur_lfb_x, g_cur_lfb_y, CURSOR_W, CURSOR_H);

    /* 2. Paint new cursor directly onto LFB without touching g_backbuf */
    uint32_t outline = encode_color(0xFF000000);
    uint32_t fill    = encode_color(0xFFFFFFFF);
    uint8_t *lfb = (uint8_t *)g_fb->address;
    for (int r = 0; r < CURSOR_H; ++r) {
        int32_t py = my + r;
        if (py < 0 || (uint64_t)py >= g_fb->height) continue;
        volatile uint32_t *row = (volatile uint32_t *)(lfb + (size_t)py * g_fb->pitch);
        for (int c = 0; c < CURSOR_W; ++c) {
            uint8_t s = mouse_sprite[r][c];
            if (s == 0) continue;
            int32_t px = mx + c;
            if (px >= 0 && (uint64_t)px < g_fb->width)
                row[px] = (s == 1) ? outline : fill;
        }
    }
    g_cur_lfb_x = mx;
    g_cur_lfb_y = my;
}

void fb_draw_cursor_overlay(int32_t x, int32_t y)
{
    if (!g_fb)
        return;
    uint32_t outline = encode_color(0xFF000000);
    uint32_t fill    = encode_color(0xFFFFFFFF);
    for (int r = 0; r < CURSOR_H; ++r) {
        for (int c = 0; c < CURSOR_W; ++c) {
            uint8_t s = mouse_sprite[r][c];
            if (s == 0)
                continue;
            int32_t px = x + c;
            int32_t py = y + r;
            if (px >= 0 && py >= 0 && (uint64_t)px < g_fb->width && (uint64_t)py < g_fb->height)
                put_pixel_raw((uint32_t)px, (uint32_t)py, (s == 1) ? outline : fill);
        }
    }
}

void fb_cursor_hide(void)
{
    if (!g_fb || !g_mouse_visible)
        return;
    for (int r = 0; r < CURSOR_H; ++r) {
        for (int c = 0; c < CURSOR_W; ++c) {
            if (mouse_sprite[r][c] == 0)
                continue;
            int32_t px = g_mouse_px + c;
            int32_t py = g_mouse_py + r;
            if (px >= 0 && py >= 0 && (uint64_t)px < g_fb->width && (uint64_t)py < g_fb->height)
                put_pixel_raw((uint32_t)px, (uint32_t)py, g_cursor_saved[r][c]);
        }
    }
    g_mouse_visible = 0;
}

void fb_cursor_move(int32_t x, int32_t y)
{
    if (!g_fb)
        return;
    fb_cursor_hide();
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if ((uint64_t)x >= g_fb->width)  x = (int32_t)g_fb->width - 1;
    if ((uint64_t)y >= g_fb->height) y = (int32_t)g_fb->height - 1;

    g_mouse_px = x;
    g_mouse_py = y;
    uint32_t outline = encode_color(0xFF000000);
    uint32_t fill    = encode_color(0xFFFFFFFF);

    for (int r = 0; r < CURSOR_H; ++r) {
        for (int c = 0; c < CURSOR_W; ++c) {
            uint8_t s = mouse_sprite[r][c];
            if (s == 0)
                continue;
            int32_t px = x + c;
            int32_t py = y + r;
            if (px >= 0 && py >= 0 && (uint64_t)px < g_fb->width && (uint64_t)py < g_fb->height) {
                g_cursor_saved[r][c] = get_pixel_raw((uint32_t)px, (uint32_t)py);
                put_pixel_raw((uint32_t)px, (uint32_t)py, (s == 1) ? outline : fill);
            }
        }
    }
    g_mouse_visible = 1;
}

void fb_fill_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb)
{
    if (!g_fb || w == 0 || h == 0)
        return;
    int32_t x0 = (int32_t)x, y0 = (int32_t)y;
    int32_t x1 = x0 + (int32_t)w, y1 = y0 + (int32_t)h;
    int32_t bx0 = g_clip_on ? g_clip_x0 : 0;
    int32_t by0 = g_clip_on ? g_clip_y0 : 0;
    int32_t bx1 = g_clip_on ? g_clip_x1 : (int32_t)g_fb->width;
    int32_t by1 = g_clip_on ? g_clip_y1 : (int32_t)g_fb->height;
    if (x0 < bx0) x0 = bx0;
    if (y0 < by0) y0 = by0;
    if (x1 > bx1) x1 = bx1;
    if (y1 > by1) y1 = by1;
    if (x0 >= x1 || y0 >= y1)
        return;
    uint32_t enc = encode_color(rgb);
    uint32_t cw = (uint32_t)(x1 - x0);
    uint8_t *base = draw_target();
    for (int32_t py = y0; py < y1; ++py) {
        uint32_t *row = (uint32_t *)(base + (size_t)py * g_fb->pitch) + x0;
        size_t cnt = cw;
        __asm__ volatile("rep stosl" : "+D"(row), "+c"(cnt) : "a"(enc) : "memory");
    }
}

static inline uint32_t blend_rgb(uint32_t dst_rgb, uint32_t src_rgb, uint8_t alpha)
{
    uint32_t inv = 255u - alpha;
    uint32_t r = (((src_rgb >> 16) & 0xFFu) * alpha + ((dst_rgb >> 16) & 0xFFu) * inv) >> 8;
    uint32_t g = (((src_rgb >> 8)  & 0xFFu) * alpha + ((dst_rgb >> 8)  & 0xFFu) * inv) >> 8;
    uint32_t b = (( src_rgb        & 0xFFu) * alpha + ( dst_rgb        & 0xFFu) * inv) >> 8;
    return (r << 16) | (g << 8) | b;
}

static void fill_span_alpha(uint8_t *base, int32_t y, int32_t x0, int32_t x1, uint32_t rgb, uint8_t alpha)
{
    int32_t bx0 = g_clip_on ? g_clip_x0 : 0;
    int32_t by0 = g_clip_on ? g_clip_y0 : 0;
    int32_t bx1 = g_clip_on ? g_clip_x1 : (int32_t)g_fb->width;
    int32_t by1 = g_clip_on ? g_clip_y1 : (int32_t)g_fb->height;
    if (y < by0 || y >= by1) return;
    if (x0 < bx0) x0 = bx0;
    if (x1 > bx1) x1 = bx1;
    if (x0 >= x1) return;
    uint32_t *row = (uint32_t *)(base + (size_t)y * g_fb->pitch);
    if (alpha == 255) {
        uint32_t enc = encode_color(rgb);
        uint32_t *dst = row + x0;
        size_t cnt = (size_t)(x1 - x0);
        __asm__ volatile("rep stosl" : "+D"(dst), "+c"(cnt) : "a"(enc) : "memory");
        return;
    }
    for (int32_t x = x0; x < x1; ++x)
        row[x] = blend_rgb(row[x], rgb, alpha);
}

void fb_fill_rect_alpha(int32_t x, int32_t y, int32_t w, int32_t h, uint32_t rgb, uint8_t alpha)
{
    if (!g_fb || w <= 0 || h <= 0 || alpha == 0) return;
    uint8_t *base = draw_target();
    int32_t y0 = y < 0 ? 0 : y;
    int32_t y1 = (y + h > (int32_t)g_fb->height) ? (int32_t)g_fb->height : (y + h);
    for (int32_t py = y0; py < y1; ++py)
        fill_span_alpha(base, py, x, x + w, rgb, alpha);
}

static int32_t rrect_inset(int32_t row, int32_t h, int32_t r)
{
    if (r <= 0) return 0;
    int32_t dy = -1;
    if (row < r) dy = r - 1 - row;
    else if (row >= h - r) dy = row - (h - r);
    if (dy < 0) return 0;
    int32_t dx = r;
    while (dx > 0 && (dx * dx + dy * dy) > r * r) --dx;
    return r - dx;
}

void fb_fill_round_rect_alpha(int32_t x, int32_t y, int32_t w, int32_t h, int32_t r, uint32_t rgb, uint8_t alpha)
{
    if (!g_fb || w <= 0 || h <= 0 || alpha == 0) return;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    uint8_t *base = draw_target();
    for (int32_t row = 0; row < h; ++row) {
        int32_t ins = rrect_inset(row, h, r);
        fill_span_alpha(base, y + row, x + ins, x + w - ins, rgb, alpha);
    }
}

void fb_fill_round_rect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t r, uint32_t rgb)
{
    fb_fill_round_rect_alpha(x, y, w, h, r, rgb, 255);
}

void fb_draw_round_rect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t r, uint32_t rgb)
{
    if (!g_fb || w <= 2 || h <= 2) return;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    uint32_t enc = encode_color(rgb);
    uint8_t *base = draw_target();
    for (int32_t row = 0; row < h; ++row) {
        int32_t py = y + row;
        if (py < 0 || py >= (int32_t)g_fb->height) continue;
        int32_t ins = rrect_inset(row, h, r);
        int32_t lx = x + ins, rx = x + w - 1 - ins;
        uint32_t *dst = (uint32_t *)(base + (size_t)py * g_fb->pitch);
        if (row == 0 || row == h - 1) {
            for (int32_t px = lx; px <= rx; ++px)
                if (px >= 0 && px < (int32_t)g_fb->width) dst[px] = enc;
        } else {
            int32_t prev_ins = rrect_inset(row - 1, h, r);
            int32_t next_ins = rrect_inset(row + 1, h, r);
            int32_t span = 1;
            if (prev_ins > ins) span = prev_ins - ins;
            else if (next_ins > ins) span = next_ins - ins;
            for (int32_t k = 0; k < span; ++k) {
                if (lx + k >= 0 && lx + k < (int32_t)g_fb->width) dst[lx + k] = enc;
                if (rx - k >= 0 && rx - k < (int32_t)g_fb->width) dst[rx - k] = enc;
            }
        }
    }
}

void fb_fill_circle(int32_t cx, int32_t cy, int32_t r, uint32_t rgb)
{
    if (!g_fb || r <= 0) return;
    uint32_t enc = encode_color(rgb);
    uint8_t *base = draw_target();
    for (int32_t dy = -r; dy <= r; ++dy) {
        int32_t py = cy + dy;
        if (py < 0 || py >= (int32_t)g_fb->height) continue;
        int32_t dx = r;
        while (dx > 0 && dx * dx + dy * dy > r * r) --dx;
        int32_t x0 = (cx - dx < 0) ? 0 : (cx - dx);
        int32_t x1 = (cx + dx + 1 > (int32_t)g_fb->width) ? (int32_t)g_fb->width : (cx + dx + 1);
        if (x0 < x1) {
            uint32_t *dst = (uint32_t *)(base + (size_t)py * g_fb->pitch) + x0;
            size_t cnt = (size_t)(x1 - x0);
            __asm__ volatile("rep stosl" : "+D"(dst), "+c"(cnt) : "a"(enc) : "memory");
        }
    }
}

void fb_draw_line(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t rgb)
{
    if (!g_fb) return;
    int32_t dx = (x1 > x0) ? (x1 - x0) : (x0 - x1);
    int32_t sx = (x0 < x1) ? 1 : -1;
    int32_t dy = -((y1 > y0) ? (y1 - y0) : (y0 - y1));
    int32_t sy = (y0 < y1) ? 1 : -1;
    int32_t err = dx + dy;
    uint32_t enc = encode_color(rgb);
    for (;;) {
        if (x0 >= 0 && y0 >= 0 && x0 < (int32_t)g_fb->width && y0 < (int32_t)g_fb->height)
            put_pixel_raw((uint32_t)x0, (uint32_t)y0, enc);
        if (x0 == x1 && y0 == y1) break;
        int32_t e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

void fb_draw_wallpaper(int theme_id)
{
    if (!g_fb || !g_backbuf) return;
    uint32_t W = (uint32_t)g_fb->width;
    uint32_t H = (uint32_t)g_fb->height;
    size_t bytes = (size_t)H * g_fb->pitch;

    if (!g_wallbuf || g_wall_w != W || g_wall_h != H || g_wall_theme != theme_id) {
        size_t pages = (bytes + PAGE_SIZE - 1) / PAGE_SIZE;
        if (!g_wallbuf || pages != g_wall_pages) {
            if (g_wall_phys && g_wall_pages)
                pmm_free_pages(g_wall_phys, g_wall_pages);
            g_wall_phys = pmm_alloc_pages(pages);
            if (!g_wall_phys) {
                fb_fill_gradient_v(0, 0, W, H, 0x070D1D, 0x102347);
                return;
            }
            g_wall_pages = pages;
            g_wallbuf = (uint8_t *)(uintptr_t)phys_to_virt(g_wall_phys);
        }
        g_wall_w = W;
        g_wall_h = H;
        g_wall_theme = theme_id;

        /* Render rich multi-orb Aurora Mesh Wallpaper into cached buffer once */
        uint32_t c_top = 0x060B18, c_bot = 0x0D1E3A;
        uint32_t orb1 = 0x1D4ED8, orb2 = 0x7C3AED, orb3 = 0x059669;
        if (theme_id == 1) { /* Cyber Neon */
            c_top = 0x080714; c_bot = 0x170D2E;
            orb1 = 0x0891B2; orb2 = 0xDB2777; orb3 = 0x6D28D9;
        } else if (theme_id == 2) { /* Obsidian Gold */
            c_top = 0x090A0F; c_bot = 0x181622;
            orb1 = 0xB45309; orb2 = 0x0F766E; orb3 = 0x4338CA;
        }

        int32_t r0 = (int32_t)((c_top >> 16) & 0xFF), g0 = (int32_t)((c_top >> 8) & 0xFF), b0 = (int32_t)(c_top & 0xFF);
        int32_t r1 = (int32_t)((c_bot >> 16) & 0xFF), g1 = (int32_t)((c_bot >> 8) & 0xFF), b1 = (int32_t)(c_bot & 0xFF);

        int32_t o1x = (int32_t)(W * 22 / 100), o1y = (int32_t)(H * 28 / 100);
        int32_t o2x = (int32_t)(W * 78 / 100), o2y = (int32_t)(H * 24 / 100);
        int32_t o3x = (int32_t)(W * 55 / 100), o3y = (int32_t)(H * 78 / 100);
        int64_t rad2 = (int64_t)(W / 2) * (int64_t)(W / 2);
        if (rad2 < 100000) rad2 = 100000;

        for (uint32_t y = 0; y < H; ++y) {
            int32_t br = r0 + ((r1 - r0) * (int32_t)y) / (int32_t)(H > 1 ? H - 1 : 1);
            int32_t bg = g0 + ((g1 - g0) * (int32_t)y) / (int32_t)(H > 1 ? H - 1 : 1);
            int32_t bb = b0 + ((b1 - b0) * (int32_t)y) / (int32_t)(H > 1 ? H - 1 : 1);
            uint32_t *row = (uint32_t *)(g_wallbuf + (size_t)y * g_fb->pitch);

            for (uint32_t x = 0; x < W; ++x) {
                int32_t r = br, g = bg, b = bb;
                int64_t d1 = (int64_t)((int32_t)x - o1x) * ((int32_t)x - o1x) + (int64_t)((int32_t)y - o1y) * ((int32_t)y - o1y);
                if (d1 < rad2) {
                    int32_t w1 = (int32_t)(((rad2 - d1) * 95) / rad2);
                    r += (((int32_t)((orb1 >> 16) & 0xFF) - r) * w1) >> 8;
                    g += (((int32_t)((orb1 >> 8)  & 0xFF) - g) * w1) >> 8;
                    b += (((int32_t)( orb1        & 0xFF) - b) * w1) >> 8;
                }
                int64_t d2 = (int64_t)((int32_t)x - o2x) * ((int32_t)x - o2x) + (int64_t)((int32_t)y - o2y) * ((int32_t)y - o2y);
                if (d2 < rad2) {
                    int32_t w2 = (int32_t)(((rad2 - d2) * 85) / rad2);
                    r += (((int32_t)((orb2 >> 16) & 0xFF) - r) * w2) >> 8;
                    g += (((int32_t)((orb2 >> 8)  & 0xFF) - g) * w2) >> 8;
                    b += (((int32_t)( orb2        & 0xFF) - b) * w2) >> 8;
                }
                int64_t d3 = (int64_t)((int32_t)x - o3x) * ((int32_t)x - o3x) + (int64_t)((int32_t)y - o3y) * ((int32_t)y - o3y);
                if (d3 < rad2) {
                    int32_t w3 = (int32_t)(((rad2 - d3) * 65) / rad2);
                    r += (((int32_t)((orb3 >> 16) & 0xFF) - r) * w3) >> 8;
                    g += (((int32_t)((orb3 >> 8)  & 0xFF) - g) * w3) >> 8;
                    b += (((int32_t)( orb3        & 0xFF) - b) * w3) >> 8;
                }
                /* Subtle architectural dot grid every 32px */
                if ((x & 31u) == 0 && (y & 31u) == 0) {
                    r += 16; g += 22; b += 34;
                }
                if (r > 255) r = 255; if (g > 255) g = 255; if (b > 255) b = 255;
                row[x] = (uint32_t)((r << 16) | (g << 8) | b);
            }
        }
    }

    size_t qwords = bytes / 8;
    void *dst = (void *)g_backbuf;
    const void *src = (const void *)g_wallbuf;
    __asm__ volatile("rep movsq" : "+D"(dst), "+S"(src), "+c"(qwords) : : "memory");
}

void fb_blit_xrgb(int32_t dx, int32_t dy, int32_t w, int32_t h, const uint32_t *src)
{
    if (!g_fb || !src || w <= 0 || h <= 0)
        return;
    int32_t sx0 = 0, sy0 = 0;
    int32_t x0 = dx, y0 = dy;
    int32_t cw = w, ch = h;
    if (x0 < 0) { sx0 = -x0; cw += x0; x0 = 0; }
    if (y0 < 0) { sy0 = -y0; ch += y0; y0 = 0; }
    if (x0 + cw > (int32_t)g_fb->width)  cw = (int32_t)g_fb->width - x0;
    if (y0 + ch > (int32_t)g_fb->height) ch = (int32_t)g_fb->height - y0;
    if (cw <= 0 || ch <= 0) return;

    int fast = (g_fb->red_mask_shift == 16 && g_fb->green_mask_shift == 8 && g_fb->blue_mask_shift == 0);
    uint8_t *dst_base = draw_target();
    for (int32_t row = 0; row < ch; ++row) {
        uint32_t *dst = (uint32_t *)(dst_base + (size_t)(y0 + row) * g_fb->pitch) + x0;
        const uint32_t *srow = src + (size_t)(sy0 + row) * (size_t)w + sx0;
        if (fast) {
            kmemcpy(dst, srow, (size_t)cw * 4u);
        } else {
            for (int32_t col = 0; col < cw; ++col)
                dst[col] = encode_color(srow[col]);
        }
    }
}

/* Shows a picture of sw x sh pixels in dw x dh pixels, cut to the clip area and screen */
void fb_blit_scaled(int32_t dx, int32_t dy, int32_t dw, int32_t dh, const uint32_t *src, int32_t sw, int32_t sh)
{
    if (!g_fb || !src || dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0) return;
    int32_t x0 = dx < 0 ? 0 : dx, y0 = dy < 0 ? 0 : dy, x1 = dx + dw, y1 = dy + dh;
    if (x1 > (int32_t)g_fb->width)  x1 = (int32_t)g_fb->width;
    if (y1 > (int32_t)g_fb->height) y1 = (int32_t)g_fb->height;
    int fast = (g_fb->red_mask_shift == 16 && g_fb->green_mask_shift == 8 && g_fb->blue_mask_shift == 0);
    uint8_t *base = draw_target();
    uint32_t step = (uint32_t)(((uint64_t)sw << 16) / (uint32_t)dw);
    for (int32_t y = y0; y < y1; ++y) {
        uint32_t *dst = (uint32_t *)(base + (size_t)y * g_fb->pitch);
        const uint32_t *row = src + (size_t)((int64_t)(y - dy) * sh / dh) * (size_t)sw;
        uint32_t fx = (uint32_t)(x0 - dx) * step;
        for (int32_t x = x0; x < x1; ++x, fx += step)
            dst[x] = fast ? row[fx >> 16] : encode_color(row[fx >> 16]);
    }
}

/* Part of a picture: w x h pixels from its upper left corner */
void fb_blit_part(int32_t dx, int32_t dy, int32_t w, int32_t h, const uint32_t *src, int32_t stride)
{
    if (!src) return;
    for (int32_t y = 0; y < h; ++y) fb_blit_xrgb(dx, dy + y, w, 1, src + (size_t)y * (size_t)stride);
}

void fb_draw_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb)
{
    if (!g_fb || w == 0 || h == 0)
        return;
    fb_fill_rect(x, y, w, 1, rgb);
    fb_fill_rect(x, y + h - 1, w, 1, rgb);
    fb_fill_rect(x, y, 1, h, rgb);
    fb_fill_rect(x + w - 1, y, 1, h, rgb);
}

void fb_fill_gradient_v(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t top_rgb, uint32_t bot_rgb)
{
    if (!g_fb || w == 0 || h == 0 || x >= g_fb->width || y >= g_fb->height)
        return;
    uint32_t r0 = (top_rgb >> 16) & 0xFF, g0 = (top_rgb >> 8) & 0xFF, b0 = top_rgb & 0xFF;
    uint32_t r1 = (bot_rgb >> 16) & 0xFF, g1 = (bot_rgb >> 8) & 0xFF, b1 = bot_rgb & 0xFF;
    uint32_t x_end = x + w;
    uint32_t y_end = y + h;
    if (x_end > g_fb->width)  x_end = (uint32_t)g_fb->width;
    if (y_end > g_fb->height) y_end = (uint32_t)g_fb->height;
    uint32_t denom = (h > 1) ? (h - 1) : 1;
    uint8_t *base = draw_target();

    for (uint32_t i = 0; y + i < y_end; ++i) {
        uint32_t r = r0 + ((int32_t)(r1 - r0) * (int32_t)i) / (int32_t)denom;
        uint32_t g = g0 + ((int32_t)(g1 - g0) * (int32_t)i) / (int32_t)denom;
        uint32_t b = b0 + ((int32_t)(b1 - b0) * (int32_t)i) / (int32_t)denom;
        uint32_t enc = encode_color(0xFF000000u | (r << 16) | (g << 8) | b);
        volatile uint32_t *row = (volatile uint32_t *)(base + (size_t)(y + i) * g_fb->pitch);
        for (uint32_t px = x; px < x_end; ++px)
            row[px] = enc;
    }
}

void fb_clear(uint32_t bg_rgb)
{
    if (!g_fb)
        return;
    g_mouse_visible = 0;
    g_bg = bg_rgb;
    fb_fill_rect(0, 0, (uint32_t)g_fb->width, (uint32_t)g_fb->height, bg_rgb);
    g_cursor_col = 1;
    g_cursor_row = 1;
}

void fb_init(struct limine_framebuffer *fb)
{
    if (!fb || !fb->address || fb->bpp != 32) {
        g_fb = 0;
        return;
    }
    g_fb = fb;
    g_backbuf = 0;
    g_scale = (fb->width >= 960 && fb->height >= 600) ? 2 : 1;
    uint32_t cell_w = 8 * g_scale;
    uint32_t cell_h = 9 * g_scale;
    g_max_cols = (uint32_t)(fb->width / cell_w);
    g_max_rows = (uint32_t)(fb->height / cell_h);
    if (g_max_rows > 4)
        g_max_rows -= 2;
    fb_clear(0xFF0B1220);
}

int fb_ready(void)
{
    return g_fb != 0;
}

void fb_set_color(uint32_t fg_rgb, uint32_t bg_rgb)
{
    g_fg = fg_rgb;
    g_bg = bg_rgb;
}

static void draw_glyph_scaled(uint32_t px0, uint32_t py0, char ch,
                              uint32_t fg_rgb, uint32_t bg_rgb,
                              int transparent_bg, uint32_t scale)
{
    if (!g_fb)
        return;
    const uint8_t *glyph = font8x8_glyph((uint8_t)ch);
    uint32_t fg = encode_color(fg_rgb);
    uint32_t bg = encode_color(bg_rgb);

    for (uint32_t gy = 0; gy < 8; ++gy) {
        uint8_t bits = glyph[gy];
        for (uint32_t gx = 0; gx < 8; ++gx) {
            int on = (bits & (0x80 >> gx)) != 0;
            if (!on && transparent_bg)
                continue;
            uint32_t color = on ? fg : bg;
            for (uint32_t sy = 0; sy < scale; ++sy) {
                for (uint32_t sx = 0; sx < scale; ++sx) {
                    put_pixel_raw(px0 + gx * scale + sx, py0 + gy * scale + sy, color);
                }
            }
        }
    }
    if (!transparent_bg) {
        for (uint32_t sy = 0; sy < scale; ++sy) {
            for (uint32_t gx = 0; gx < 8 * scale; ++gx) {
                put_pixel_raw(px0 + gx, py0 + 8 * scale + sy, bg);
            }
        }
    }
}

void fb_draw_text_scaled(uint32_t px, uint32_t py, uint32_t fg_rgb, uint32_t bg_rgb,
                         int transparent_bg, uint32_t scale, const char *str)
{
    if (!g_fb || !str || scale == 0)
        return;
    uint32_t step = 8 * scale;
    int32_t x0 = (int32_t)px, y0 = (int32_t)py;
    int32_t max_x = g_clip_on ? g_clip_x1 : (int32_t)g_fb->width;
    if (g_clip_on && (y0 + (int32_t)step <= g_clip_y0 || y0 >= g_clip_y1))
        return;
    while (*str) {
        if (x0 + (int32_t)step > max_x) break;
        char ch = (char)font8x8_next(&str);
        if (!g_clip_on || x0 >= g_clip_x0)
            draw_glyph_scaled((uint32_t)x0, (uint32_t)y0, ch, fg_rgb, bg_rgb, transparent_bg, scale);
        x0 += (int32_t)step;
    }
}

void fb_draw_text_at(uint32_t px, uint32_t py, uint32_t fg_rgb, uint32_t bg_rgb, const char *str)
{
    fb_draw_text_scaled(px, py, fg_rgb, bg_rgb, 0, g_scale, str);
}

static void fb_scroll_line(void)
{
    if (!g_fb)
        return;
    uint32_t cell_h = 9 * g_scale;
    uint32_t console_bottom = g_max_rows * cell_h;
    if (cell_h >= console_bottom)
        return;
    uint8_t *base = draw_target();
    size_t copy_rows = (size_t)console_bottom - cell_h;
    kmemmove(base, base + (size_t)cell_h * g_fb->pitch, copy_rows * g_fb->pitch);
    fb_fill_rect(0, console_bottom - cell_h, (uint32_t)g_fb->width, cell_h, g_bg);
}

void fb_putc(char ch)
{
    if (!g_fb)
        return;
    if (ch == '\r') {
        g_cursor_col = 1;
        return;
    }
    if (ch == '\b') {
        if (g_cursor_col > 1) {
            --g_cursor_col;
            draw_glyph_scaled(g_cursor_col * (8 * g_scale), g_cursor_row * (9 * g_scale),
                              ' ', g_fg, g_bg, 0, g_scale);
        }
        return;
    }
    if (ch == '\n') {
        g_cursor_col = 1;
        ++g_cursor_row;
    } else if (ch == '\t') {
        uint32_t next = (g_cursor_col + 4) & ~3u;
        while (g_cursor_col < next && g_cursor_col < g_max_cols - 1) {
            draw_glyph_scaled(g_cursor_col * (8 * g_scale), g_cursor_row * (9 * g_scale),
                              ' ', g_fg, g_bg, 0, g_scale);
            ++g_cursor_col;
        }
    } else {
        draw_glyph_scaled(g_cursor_col * (8 * g_scale), g_cursor_row * (9 * g_scale),
                          ch, g_fg, g_bg, 0, g_scale);
        ++g_cursor_col;
        if (g_cursor_col >= g_max_cols - 1) {
            g_cursor_col = 1;
            ++g_cursor_row;
        }
    }

    while (g_cursor_row >= g_max_rows) {
        fb_scroll_line();
        --g_cursor_row;
    }
}

void fb_puts(const char *str)
{
    if (!str)
        return;
    while (*str)
        fb_putc(*str++);
}

void fb_printf(const char *fmt, ...)
{
    char buf[1024];
    va_list args;
    va_start(args, fmt);
    kvsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    fb_puts(buf);
}

void fb_get_info(uint64_t *width, uint64_t *height, uint64_t *pitch, uint16_t *bpp)
{
    if (!g_fb)
        return;
    if (width)  *width = g_fb->width;
    if (height) *height = g_fb->height;
    if (pitch)  *pitch = g_fb->pitch;
    if (bpp)    *bpp = g_fb->bpp;
}
