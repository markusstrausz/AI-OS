#ifndef AIOS_PS2_H
#define AIOS_PS2_H

#include <stdint.h>

#define PS2_KEY_UP    0x11
#define PS2_KEY_DOWN  0x12
#define PS2_KEY_LEFT  0x13
#define PS2_KEY_RIGHT 0x14
#define PS2_KEY_HOME  0x1C
#define PS2_KEY_END   0x1D
#define PS2_KEY_PGUP  0x1E
#define PS2_KEY_PGDN  0x1F
/* With Shift (0x88..) and with Ctrl (0x90..), each in the order above */
#define PS2_KEY_SHIFTED 0x88
#define PS2_KEY_CTRLED  0x90
/* Ctrl+Q/R/S/T: their usual codes 17..20 are the cursor keys here */
#define PS2_KEY_F10     0x98   /* opens the menu */
#define PS2_CTRL_Q    0x84
#define PS2_CTRL_R    0x85
#define PS2_CTRL_S    0x86
#define PS2_CTRL_T    0x87

/* Applies Shift and Ctrl to a cursor key code */
char ps2_mod_cursor(char key, int shift, int ctrl);
/* The plain cursor key for a code from PS2_KEY_SHIFTED on; others stay */
char ps2_plain_key(char key);
/* Code for Ctrl + letter a..z */
char ps2_ctrl_letter(char letter);

typedef enum {
    KEYMAP_US = 0,
    KEYMAP_DE = 1
} KeymapId;

void        ps2_set_keymap(KeymapId km);
KeymapId    ps2_get_keymap(void);
const char *ps2_keymap_name(void);

void ps2_init(int32_t screen_width, int32_t screen_height);
void ps2_set_bounds(int32_t screen_width, int32_t screen_height);

int  ps2_has_key(void);
char ps2_getchar(void);
void ps2_poll_repeat(void);
uint64_t ps2_key_irqs(void);
void ps2_inject_key(char ch);

void ps2_mouse_get_state(int32_t *x_out, int32_t *y_out, uint8_t *buttons_out);
int  ps2_mouse_next_event(int32_t *x_out, int32_t *y_out, uint8_t *buttons_out);
int  ps2_mouse_take_overflow(void);
int  ps2_mouse_consume_dirty(void);
int32_t ps2_mouse_consume_wheel(void);
uint64_t ps2_mouse_irqs(void);
void ps2_inject_mouse(int32_t dx, int32_t dy, uint8_t buttons);
void ps2_inject_mouse_abs(int32_t abs_x, int32_t abs_y, int32_t max_x, int32_t max_y, uint8_t buttons);
void ps2_inject_mouse_wheel(int32_t dz);

#endif
