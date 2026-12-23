#include "ps2.h"
#include "io.h"
#include "mouse_queue.h"
#include "serial.h"
#include "timer.h"
#include "../cpu/idt.h"
#include "../cpu/pic.h"
#include "../lib/sync.h"

#define PS2_DATA   0x60
#define PS2_STATUS 0x64
#define PS2_CMD    0x64

#define KEY_BUF_SIZE        128
#define KEY_REPEAT_DELAY_MS 450u
#define KEY_REPEAT_RATE_MS  40u

static volatile char g_key_buf[KEY_BUF_SIZE];
static volatile uint32_t g_key_head = 0;
static volatile uint32_t g_key_tail = 0;
static volatile uint64_t g_key_irqs = 0;

static volatile uint8_t  g_held_sc = 0;
static volatile uint8_t  g_held_ext = 0;
static volatile char     g_held_ch = 0;
static volatile uint64_t g_held_next_ms = 0;

static int g_shift_left = 0;
static int g_shift_right = 0;
static int g_ctrl = 0;
static int g_altgr = 0;
static int g_caps_lock = 0;
static int g_ext_prefix = 0;
static volatile KeymapId g_keymap = KEYMAP_US;

static int32_t g_max_x = 1279;
static int32_t g_max_y = 799;
static volatile int32_t g_mouse_x = 640;
static volatile int32_t g_mouse_y = 400;
static volatile uint8_t g_mouse_buttons = 0;
static MouseQueue g_mouse_queue;
static Spinlock g_mouse_lock = {0};
static volatile uint64_t g_mouse_irqs = 0;
static volatile int g_mouse_dirty = 0;
static volatile int32_t g_mouse_wheel = 0;
static int g_mouse_has_wheel = 0;
static uint8_t g_mouse_packet[4];
static uint8_t g_mouse_cycle = 0;

static void mouse_record(int32_t x, int32_t y, uint8_t buttons)
{
    buttons &= 0x07u;
    int transition = buttons != g_mouse_buttons;
    if (x != g_mouse_x || y != g_mouse_y || transition) {
        mouse_queue_push(&g_mouse_queue, x, y, buttons, transition);
        g_mouse_x = x;
        g_mouse_y = y;
        g_mouse_buttons = buttons;
        g_mouse_dirty = 1;
    }
}

static const char scancode_normal[128] = {
    0, 27, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b',
    '\t', 'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n',
    0, 'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`',
    0, '\\', 'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/', 0,
    '*', 0, ' ', 0
};

static const char scancode_shift[128] = {
    0, 27, '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', '\b',
    '\t', 'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\n',
    0, 'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~',
    0, '|', 'Z', 'X', 'C', 'V', 'B', 'N', 'M', '<', '>', '?', 0,
    '*', 0, ' ', 0
};

static const char scancode_de_normal[128] = {
    0, 27, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', (char)0xDF, '\'', '\b', /* Latin-1: sz, ue, oe, ae */
    '\t', 'q', 'w', 'e', 'r', 't', 'z', 'u', 'i', 'o', 'p', (char)0xFC, '+', '\n',
    0, 'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', (char)0xF6, (char)0xE4, '^',
    0, '#', 'y', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '-', 0,
    '*', 0, ' ', 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, '<'
};

static const char scancode_de_shift[128] = {
    0, 27, '!', '"', '#', '$', '%', '&', '/', '(', ')', '=', '?', '`', '\b',
    '\t', 'Q', 'W', 'E', 'R', 'T', 'Z', 'U', 'I', 'O', 'P', (char)0xDC, '*', '\n',
    0, 'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', (char)0xD6, (char)0xC4, '~',
    0, '\'', 'Y', 'X', 'C', 'V', 'B', 'N', 'M', ';', ':', '_', 0,
    '*', 0, ' ', 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, '>'
};

void ps2_set_keymap(KeymapId km)
{
    g_keymap = (km == KEYMAP_DE) ? KEYMAP_DE : KEYMAP_US;
}

KeymapId ps2_get_keymap(void)
{
    return g_keymap;
}

const char *ps2_keymap_name(void)
{
    return (g_keymap == KEYMAP_DE) ? "DE" : "US";
}

static void ps2_wait_write(void)
{
    for (uint32_t i = 0; i < 100000u; ++i) {
        if ((inb(PS2_STATUS) & 0x02u) == 0)
            return;
    }
}

static int ps2_wait_read(void)
{
    for (uint32_t i = 0; i < 100000u; ++i) {
        if (inb(PS2_STATUS) & 0x01u)
            return 1;
    }
    return 0;
}

static void ps2_flush(void)
{
    for (int i = 0; i < 64 && (inb(PS2_STATUS) & 0x01u); ++i)
        (void)inb(PS2_DATA);
}

static void ps2_mouse_write(uint8_t val)
{
    ps2_wait_write();
    outb(PS2_CMD, 0xD4);
    ps2_wait_write();
    outb(PS2_DATA, val);
}

static uint8_t ps2_read_ack(void)
{
    if (ps2_wait_read())
        return inb(PS2_DATA);
    return 0;
}

static const uint8_t g_cursor_order[8] = {
    PS2_KEY_UP, PS2_KEY_DOWN, PS2_KEY_LEFT, PS2_KEY_RIGHT, PS2_KEY_HOME, PS2_KEY_END, PS2_KEY_PGUP, PS2_KEY_PGDN
};

char ps2_mod_cursor(char key, int shift, int ctrl)
{
    if (!shift && !ctrl) return key;
    for (int i = 0; i < 8; ++i)
        if ((uint8_t)key == g_cursor_order[i]) return (char)((shift ? PS2_KEY_SHIFTED : PS2_KEY_CTRLED) + i);
    return key;
}

char ps2_plain_key(char key)
{
    uint8_t k = (uint8_t)key;
    return (k >= PS2_KEY_SHIFTED && k < PS2_KEY_CTRLED + 8) ? (char)g_cursor_order[(k - PS2_KEY_SHIFTED) & 7u] : key;
}

char ps2_ctrl_letter(char letter)
{
    return (letter >= 'q' && letter <= 't') ? (char)(PS2_CTRL_Q + (letter - 'q')) : (char)(letter - 'a' + 1);
}

static void push_char(char ch)
{
    uint32_t next = (g_key_head + 1u) % KEY_BUF_SIZE;
    if (next != g_key_tail) {
        g_key_buf[g_key_head] = ch;
        g_key_head = next;
    }
}

static void ps2_clear_hold(void)
{
    g_held_sc = 0;
    g_held_ext = 0;
    g_held_ch = 0;
    g_held_next_ms = 0;
}

static void ps2_track_hold(uint8_t ext, uint8_t sc, char ch)
{
    if (ch == 0) {
        ps2_clear_hold();
        return;
    }
    g_held_sc = sc;
    g_held_ext = ext;
    g_held_ch = ch;
    g_held_next_ms = timer_uptime_ms() + KEY_REPEAT_DELAY_MS;
}

static void ps2_keyboard_irq(const InterruptFrame *frame)
{
    (void)frame;
    uint8_t st = inb(PS2_STATUS);
    if (st == 0xFF || (st & 0x01u) == 0)
        return;

    uint8_t sc = inb(PS2_DATA);
    ++g_key_irqs;

    if (sc == 0xE0) {
        g_ext_prefix = 1;
        return;
    }
    if (g_ext_prefix) {
        g_ext_prefix = 0;
        if ((sc & 0x80u) != 0) {
            uint8_t make = (uint8_t)(sc & 0x7Fu);
            if (make == 0x38) { g_altgr = 0; ps2_clear_hold(); }
            else if (g_held_ext && make == g_held_sc) ps2_clear_hold();
            return;
        }
        if (sc == 0x38) { g_altgr = 1; ps2_clear_hold(); return; }
        char ext_ch = 0;
        if (sc == 0x48) ext_ch = PS2_KEY_UP;
        else if (sc == 0x50) ext_ch = PS2_KEY_DOWN;
        else if (sc == 0x4B) ext_ch = PS2_KEY_LEFT;
        else if (sc == 0x4D) ext_ch = PS2_KEY_RIGHT;
        else if (sc == 0x47) ext_ch = PS2_KEY_HOME;
        else if (sc == 0x4F) ext_ch = PS2_KEY_END;
        else if (sc == 0x49) ext_ch = PS2_KEY_PGUP;
        else if (sc == 0x51) ext_ch = PS2_KEY_PGDN;
        else if (sc == 0x53) ext_ch = 127;
        if (ext_ch) {
            ext_ch = ps2_mod_cursor(ext_ch, g_shift_left || g_shift_right, g_ctrl);
            push_char(ext_ch);
            ps2_track_hold(1, sc, ext_ch);
        }
        return;
    }

    if (sc & 0x80u) {
        uint8_t make = (uint8_t)(sc & 0x7Fu);
        if (make == 0x2A) { g_shift_left = 0; ps2_clear_hold(); }
        else if (make == 0x36) { g_shift_right = 0; ps2_clear_hold(); }
        else if (make == 0x1D) { g_ctrl = 0; ps2_clear_hold(); }
        else if (!g_held_ext && make == g_held_sc) ps2_clear_hold();
        return;
    }

    if (sc == 0x2A) { g_shift_left = 1; ps2_clear_hold(); return; }
    if (sc == 0x36) { g_shift_right = 1; ps2_clear_hold(); return; }
    if (sc == 0x1D) { g_ctrl = 1; ps2_clear_hold(); return; }
    if (sc == 0x3A) { g_caps_lock = !g_caps_lock; ps2_clear_hold(); return; }

    if (sc == 0x44) { push_char((char)PS2_KEY_F10); ps2_clear_hold(); return; }
    if (sc < 128) {
        int shifted = (g_shift_left || g_shift_right);
        const char *norm_tbl  = (g_keymap == KEYMAP_DE) ? scancode_de_normal : scancode_normal;
        const char *shift_tbl = (g_keymap == KEYMAP_DE) ? scancode_de_shift  : scancode_shift;
        char base_ch = norm_tbl[sc];
        if (g_ctrl && base_ch >= 'a' && base_ch <= 'z') {
            ps2_clear_hold();
            push_char(ps2_ctrl_letter(base_ch));
            return;
        }
        if (g_ctrl && !g_altgr) { /* zoom keys for programs */
            char zk = base_ch == '+' || base_ch == '=' ? (char)0x80 : base_ch == '-' ? (char)0x81 : base_ch == '0' ? (char)0x82 : 0;
            if (zk) { ps2_clear_hold(); push_char(zk); return; }
        }
        if (g_altgr && g_keymap == KEYMAP_DE) {
            char ag = 0;
            if (sc == 0x10) ag = '@';
            else if (sc == 0x08) ag = '{';
            else if (sc == 0x09) ag = '[';
            else if (sc == 0x0A) ag = ']';
            else if (sc == 0x0B) ag = '}';
            else if (sc == 0x0C) ag = '\\';
            else if (sc == 0x1B) ag = '~';
            else if (sc == 0x56) ag = '|';
            if (ag) {
                push_char(ag);
                ps2_track_hold(0, sc, ag);
                return;
            }
        }
        char ch = shifted ? shift_tbl[sc] : base_ch;
        if (ch >= 'a' && ch <= 'z' && (g_caps_lock ^ shifted))
            ch = (char)(ch - 'a' + 'A');
        else if (ch >= 'A' && ch <= 'Z' && g_caps_lock && !shifted)
            ch = (char)(ch - 'A' + 'a');
        if (ch != 0) {
            push_char(ch);
            if (!g_ctrl)
                ps2_track_hold(0, sc, ch);
            else
                ps2_clear_hold();
        }
    }
}

static void ps2_mouse_irq(const InterruptFrame *frame)
{
    (void)frame;
    uint8_t st = inb(PS2_STATUS);
    if (st == 0xFF || (st & 0x01u) == 0)
        return;

    uint8_t byte = inb(PS2_DATA);
    if ((st & 0x20u) == 0)
        return; /* Not from auxiliary PS/2 port */

    ++g_mouse_irqs;

    if (g_mouse_cycle == 0 && (byte & 0x08u) == 0)
        return; /* Wait for packet byte-0 sync bit */

    g_mouse_packet[g_mouse_cycle++] = byte;
    uint8_t expect = g_mouse_has_wheel ? 4u : 3u;
    if (g_mouse_cycle < expect)
        return;
    g_mouse_cycle = 0;

    uint8_t flags = g_mouse_packet[0];
    if (flags & 0xC0u)
        return; /* Discard X/Y overflow packets */

    int32_t dx = (int32_t)g_mouse_packet[1] - ((flags & 0x10u) ? 256 : 0);
    int32_t dy = (int32_t)g_mouse_packet[2] - ((flags & 0x20u) ? 256 : 0);

    if (g_mouse_has_wheel) {
        int8_t dz = (int8_t)g_mouse_packet[3];
        if (dz != 0)
            g_mouse_wheel += (dz > 0) ? 1 : -1;
    }

    int32_t adx = (dx < 0) ? -dx : dx;
    int32_t ady = (dy < 0) ? -dy : dy;
    if (adx > 4) dx = (dx * 3) / 2;
    if (ady > 4) dy = (dy * 3) / 2;

    uint64_t f = spinlock_acquire(&g_mouse_lock);
    int32_t nx = g_mouse_x + dx;
    int32_t ny = g_mouse_y - dy;
    if (nx < 0) nx = 0;
    if (ny < 0) ny = 0;
    if (nx > g_max_x) nx = g_max_x;
    if (ny > g_max_y) ny = g_max_y;

    mouse_record(nx, ny, flags);
    spinlock_release(&g_mouse_lock, f);
}

void ps2_set_bounds(int32_t screen_width, int32_t screen_height)
{
    uint64_t f = spinlock_acquire(&g_mouse_lock);
    g_max_x = (screen_width > 0) ? (screen_width - 1) : 1279;
    g_max_y = (screen_height > 0) ? (screen_height - 1) : 799;
    int32_t x = g_mouse_x > g_max_x ? g_max_x : g_mouse_x;
    int32_t y = g_mouse_y > g_max_y ? g_max_y : g_mouse_y;
    mouse_record(x, y, g_mouse_buttons);
    g_mouse_dirty = 1;
    spinlock_release(&g_mouse_lock, f);
}

void ps2_init(int32_t screen_width, int32_t screen_height)
{
    g_max_x = (screen_width > 1) ? (screen_width - 1) : 1023;
    g_max_y = (screen_height > 1) ? (screen_height - 1) : 767;
    g_mouse_x = g_max_x / 2;
    g_mouse_y = g_max_y / 2;
    g_mouse_buttons = 0;
    g_mouse_dirty = 1;
    g_mouse_cycle = 0;

    /* Safely register IRQs even if a modern USB-only PC lacks legacy 8042 hardware */
    if (inb(PS2_STATUS) == 0xFF) {
        serial_puts("[PS2 ] No 8042 controller detected (floating bus 0xFF); skipping hardware probe\n");
        irq_register(1, ps2_keyboard_irq);
        irq_register(12, ps2_mouse_irq);
        pic_unmask(1);
        pic_unmask(12);
        return;
    }

    /* Disable keyboard and mouse ports during setup */
    ps2_wait_write(); outb(PS2_CMD, 0xAD);
    ps2_wait_write(); outb(PS2_CMD, 0xA7);
    ps2_flush();

    /* Enable IRQ1 (bit 0) + IRQ12 (bit 1) + enable both clocks (clear bits 4 & 5) */
    ps2_wait_write(); outb(PS2_CMD, 0x20);
    uint8_t cfg = ps2_read_ack();
    cfg = (uint8_t)((cfg | 0x03u) & ~0x30u);
    ps2_wait_write(); outb(PS2_CMD, 0x60);
    ps2_wait_write(); outb(PS2_DATA, cfg);

    /* Enable ports 1 & 2 */
    ps2_wait_write(); outb(PS2_CMD, 0xAE);
    ps2_wait_write(); outb(PS2_CMD, 0xA8);

    /* Keyboard typematic rate (~500ms delay, ~24Hz) & enable scanning */
    ps2_wait_write(); outb(PS2_DATA, 0xF3);
    (void)ps2_read_ack();
    ps2_wait_write(); outb(PS2_DATA, 0x22);
    (void)ps2_read_ack();
    ps2_wait_write(); outb(PS2_DATA, 0xF4);
    (void)ps2_read_ack();

    /* Mouse reset defaults + probe IntelliMouse wheel (200, 100, 80 -> ID 3) */
    ps2_mouse_write(0xF6);
    (void)ps2_read_ack();
    ps2_mouse_write(0xF3); (void)ps2_read_ack(); ps2_mouse_write(200); (void)ps2_read_ack();
    ps2_mouse_write(0xF3); (void)ps2_read_ack(); ps2_mouse_write(100); (void)ps2_read_ack();
    ps2_mouse_write(0xF3); (void)ps2_read_ack(); ps2_mouse_write(80);  (void)ps2_read_ack();
    ps2_mouse_write(0xF2);
    (void)ps2_read_ack();
    uint8_t mouse_id = ps2_read_ack();
    g_mouse_has_wheel = (mouse_id == 3 || mouse_id == 4) ? 1 : 0;
    ps2_mouse_write(0xF4);
    (void)ps2_read_ack();
    ps2_flush();

    irq_register(1, ps2_keyboard_irq);
    irq_register(12, ps2_mouse_irq);
    pic_unmask(1);
    pic_unmask(12);
}

void ps2_poll_repeat(void)
{
    uint64_t flags = irq_save();
    if (g_held_ch != 0) {
        uint64_t now = timer_uptime_ms();
        if (now >= g_held_next_ms) {
            push_char(g_held_ch);
            g_held_next_ms = now + KEY_REPEAT_RATE_MS;
        }
    }
    irq_restore(flags);
}

int ps2_has_key(void)
{
    ps2_poll_repeat();
    return g_key_head != g_key_tail;
}

char ps2_getchar(void)
{
    uint64_t flags = irq_save();
    if (g_key_head == g_key_tail) {
        irq_restore(flags);
        return 0;
    }
    char ch = g_key_buf[g_key_tail];
    g_key_tail = (g_key_tail + 1u) % KEY_BUF_SIZE;
    irq_restore(flags);
    return ch;
}

uint64_t ps2_key_irqs(void)
{
    return g_key_irqs;
}

void ps2_mouse_get_state(int32_t *x_out, int32_t *y_out, uint8_t *buttons_out)
{
    uint64_t f = spinlock_acquire(&g_mouse_lock);
    if (x_out)       *x_out = g_mouse_x;
    if (y_out)       *y_out = g_mouse_y;
    if (buttons_out) *buttons_out = g_mouse_buttons;
    spinlock_release(&g_mouse_lock, f);
}

int ps2_mouse_next_event(int32_t *x_out, int32_t *y_out, uint8_t *buttons_out)
{
    uint64_t f = spinlock_acquire(&g_mouse_lock);
    MouseEvent event;
    int pending = mouse_queue_pop(&g_mouse_queue, &event);
    if (x_out) *x_out = pending ? event.x : g_mouse_x;
    if (y_out) *y_out = pending ? event.y : g_mouse_y;
    if (buttons_out) *buttons_out = pending ? event.buttons : g_mouse_buttons;
    spinlock_release(&g_mouse_lock, f);
    return pending;
}

int ps2_mouse_take_overflow(void)
{
    uint64_t f = spinlock_acquire(&g_mouse_lock);
    int overflow = g_mouse_queue.overflow;
    g_mouse_queue.overflow = 0;
    spinlock_release(&g_mouse_lock, f);
    return overflow;
}

int ps2_mouse_consume_dirty(void)
{
    if (!g_mouse_dirty)
        return 0;
    g_mouse_dirty = 0;
    return 1;
}

int32_t ps2_mouse_consume_wheel(void)
{
    int32_t dz = g_mouse_wheel;
    g_mouse_wheel = 0;
    return dz;
}

void ps2_inject_mouse_wheel(int32_t dz)
{
    if (dz != 0) {
        g_mouse_wheel += dz;
        g_mouse_dirty = 1;
    }
}

uint64_t ps2_mouse_irqs(void)
{
    return g_mouse_irqs;
}

void ps2_inject_key(char ch)
{
    if (ch) {
        uint64_t flags = irq_save();
        push_char(ch);
        irq_restore(flags);
    }
}

void ps2_inject_mouse(int32_t dx, int32_t dy, uint8_t buttons)
{
    int32_t adx = (dx < 0) ? -dx : dx;
    int32_t ady = (dy < 0) ? -dy : dy;
    if (adx > 4) dx = (dx * 3) / 2;
    if (ady > 4) dy = (dy * 3) / 2;

    uint64_t f = spinlock_acquire(&g_mouse_lock);
    int32_t nx = g_mouse_x + dx;
    int32_t ny = g_mouse_y + dy;
    if (nx < 0) nx = 0;
    if (ny < 0) ny = 0;
    if (nx > g_max_x) nx = g_max_x;
    if (ny > g_max_y) ny = g_max_y;

    mouse_record(nx, ny, buttons);
    spinlock_release(&g_mouse_lock, f);
}

void ps2_inject_mouse_abs(int32_t abs_x, int32_t abs_y, int32_t max_x, int32_t max_y, uint8_t buttons)
{
    if (max_x <= 0) max_x = 32767;
    if (max_y <= 0) max_y = 32767;
    if (abs_x < 0) abs_x = 0;
    if (abs_x > max_x) abs_x = max_x;
    if (abs_y < 0) abs_y = 0;
    if (abs_y > max_y) abs_y = max_y;

    uint64_t f = spinlock_acquire(&g_mouse_lock);
    int32_t nx = (int32_t)(((int64_t)abs_x * (int64_t)g_max_x + (max_x / 2)) / (int64_t)max_x);
    int32_t ny = (int32_t)(((int64_t)abs_y * (int64_t)g_max_y + (max_y / 2)) / (int64_t)max_y);
    if (nx < 0) nx = 0;
    if (ny < 0) ny = 0;
    if (nx > g_max_x) nx = g_max_x;
    if (ny > g_max_y) ny = g_max_y;

    mouse_record(nx, ny, buttons);
    spinlock_release(&g_mouse_lock, f);
}
