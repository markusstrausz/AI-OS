#ifndef AIOS_FB_H
#define AIOS_FB_H

#include <stdint.h>
#include <limine.h>

void fb_init(struct limine_framebuffer *fb);
int  fb_enable_backbuffer(void);
void fb_present(void);
void fb_present_rect(int32_t x, int32_t y, int32_t w, int32_t h);
void fb_present_with_cursor(int32_t mx, int32_t my);
void fb_present_cursor_move(int32_t mx, int32_t my);
void fb_set_clip(int32_t x, int32_t y, int32_t w, int32_t h);
void fb_clear_clip(void);
int  fb_ready(void);
void fb_clear(uint32_t bg_rgb);
void fb_set_color(uint32_t fg_rgb, uint32_t bg_rgb);
void fb_fill_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb);
void fb_fill_rect_alpha(int32_t x, int32_t y, int32_t w, int32_t h, uint32_t rgb, uint8_t alpha);
void fb_fill_round_rect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t r, uint32_t rgb);
void fb_fill_round_rect_alpha(int32_t x, int32_t y, int32_t w, int32_t h, int32_t r, uint32_t rgb, uint8_t alpha);
void fb_draw_round_rect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t r, uint32_t rgb);
void fb_fill_circle(int32_t cx, int32_t cy, int32_t r, uint32_t rgb);
void fb_draw_line(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t rgb);
void fb_draw_wallpaper(int theme_id);
void fb_blit_xrgb(int32_t dx, int32_t dy, int32_t w, int32_t h, const uint32_t *src);
void fb_blit_scaled(int32_t dx, int32_t dy, int32_t dw, int32_t dh, const uint32_t *src, int32_t sw, int32_t sh);
void fb_blit_part(int32_t dx, int32_t dy, int32_t w, int32_t h, const uint32_t *src, int32_t stride);
/* 0 arrow, 1 left-right, 2 up-down, 3 falling diagonal, 4 rising diagonal */
void fb_set_cursor(int kind);
void fb_draw_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb);
void fb_fill_gradient_v(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t top_rgb, uint32_t bot_rgb);
void fb_draw_text_at(uint32_t px, uint32_t py, uint32_t fg_rgb, uint32_t bg_rgb, const char *str);
void fb_draw_text_scaled(uint32_t px, uint32_t py, uint32_t fg_rgb, uint32_t bg_rgb,
                         int transparent_bg, uint32_t scale, const char *str);
void fb_putc(char ch);
void fb_puts(const char *str);
void fb_printf(const char *fmt, ...);
void fb_get_info(uint64_t *width, uint64_t *height, uint64_t *pitch, uint16_t *bpp);
int      fb_can_resize(void);
int      fb_set_mode(uint32_t width, uint32_t height, int persist);
uint32_t fb_mode_gen(void);
void     fb_load_saved_mode(void);

void fb_draw_cursor_overlay(int32_t x, int32_t y);
void fb_cursor_hide(void);
void fb_cursor_move(int32_t x, int32_t y);

#endif
