#pragma once

#include <stdint.h>

#define GUI_WIN_TERM   0
#define GUI_WIN_SYSMON 1
#define GUI_WIN_FILES  2
#define GUI_WIN_NOTES  3
#define GUI_WIN_HW     4
#define GUI_WIN_IDE     5
#define GUI_WIN_BROWSER 6
#define GUI_WIN_GEMINI  7
#define GUI_WIN_CRASH   8
#define GUI_WIN_COUNT   9

void apps_init(void (*focus_cb)(int win_id), void (*term_cb)(const char *msg));

void apps_ide_load(const char *path);
void apps_ide_set_code(const char *code);
void apps_browser_open(const char *url);
void apps_gemini_ask_ctx(const char *prompt, const char *code_ctx);

void apps_draw_ide(int32_t x, int32_t y, int32_t w, int32_t h, int focused, int32_t mx, int32_t my);
void apps_draw_browser(int32_t x, int32_t y, int32_t w, int32_t h, int focused, int32_t mx, int32_t my);
void apps_draw_gemini(int32_t x, int32_t y, int32_t w, int32_t h, int focused, int32_t mx, int32_t my);
void apps_draw_crash(int32_t x, int32_t y, int32_t w, int32_t h, int32_t mx, int32_t my);

void apps_click_ide(int32_t x, int32_t y, int32_t w, int32_t h, int32_t mx, int32_t my);
void apps_click_browser(int32_t x, int32_t y, int32_t w, int32_t h, int32_t mx, int32_t my);
void apps_click_crash(int32_t x, int32_t y, int32_t w, int32_t h, int32_t mx, int32_t my);

void apps_key_ide(char c);
void apps_key_browser(char c);
void apps_key_gemini(char c);
void apps_drag_ide(int32_t x, int32_t y, int32_t w, int32_t h, int32_t mx, int32_t my, int up);
void apps_wheel_ide(int32_t wheel);
void apps_set_open_dir(void (*fn)(const char *dir)); /* File > Open shows this folder */
