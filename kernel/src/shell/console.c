#include "shell/console.h"
#include "shell/shell.h"
#include "dev/cfg.h"
#include "drivers/fb.h"
#include "drivers/ps2.h"
#include "drivers/serial.h"
#include "drivers/xhci.h"
#include "fs/usbvol.h"
#include "lib/kstring.h"
#include "net/net.h"
#include "proc/syscall.h"
#include "sched/sched.h"

#define CONSOLE_INPUT_CAP 128

static ShellState g_console_shell;
static char g_input[CONSOLE_INPUT_CAP];
static size_t g_input_len;
static uint32_t g_foreground;

static void console_print(const char *text, void *ctx)
{
    (void)ctx;
    serial_puts(text);
    fb_puts(text);
}

static void console_prompt(void)
{
    char prompt[160];
    ksnprintf(prompt, sizeof(prompt), "root@marinios:%s$ ", g_console_shell.cwd);
    console_print(prompt, NULL);
}

static void console_open(const char *app, const char *arg, void *ctx)
{
    (void)arg;
    (void)ctx;
    if (kstrcmp(app, "clear") == 0) {
        serial_puts("\033[2J\033[H");
        fb_clear(0xFF0B1220);
    } else {
        console_print("Grafische Anwendungen sind im Konsolenmodus nicht verfuegbar.\n", NULL);
    }
}

static void console_key(unsigned char key)
{
    uint32_t fg = term_get_fg_pid();
    if (key == 3) {
        console_print("^C\n", NULL);
        g_input_len = 0;
        if (fg) {
            sched_request_exit(fg);
            term_set_fg_pid(0);
        }
        g_foreground = 0;
        console_prompt();
    } else if (key == 4 && fg) {
        term_in_push(4);
    } else if (key == '\n') {
        console_print("\n", NULL);
        g_input[g_input_len] = '\0';
        if (fg) {
            term_in_push_str(g_input);
            term_in_push('\n');
        } else {
            shell_exec(&g_console_shell, g_input);
        }
        g_input_len = 0;
        g_foreground = term_get_fg_pid();
        if (!g_foreground) console_prompt();
    } else if (key == '\b' || key == 127) {
        if (g_input_len) {
            --g_input_len;
            serial_puts("\b \b");
            fb_putc('\b');
        }
    } else if (key >= 32 && key < 127 && g_input_len + 1 < sizeof(g_input)) {
        char text[2] = { (char)key, '\0' };
        g_input[g_input_len++] = (char)key;
        console_print(text, NULL);
    }
}

void console_run(void)
{
    OsConfig cfg;
    cfg_load(&cfg);
    ps2_set_keymap(cfg.keymap_id ? KEYMAP_DE : KEYMAP_US);
    shell_init(&g_console_shell, console_print, console_open, NULL);
    fb_clear(0xFF0B1220);
    fb_set_color(0xFFE6EDF3, 0xFF0B1220);
    char ch;
    while (term_out_pop_char(&ch)) {
        char text[2] = { ch, '\0' };
        console_print(text, NULL);
    }
    console_print("\n[CONSOLE] MariniOS: Bildschirm/Tastatur und COM1 (38400 8N1)\n"
                  "Desktop-Zustand wird nicht geladen oder automatisch gespeichert.\n"
                  "Eingabe: help; Tastaturbelegung: keymap de oder keymap us.\n", NULL);
    if (serial_start_input() != 0)
        console_print("COM1 ist nicht verfuegbar.\n", NULL);
    console_prompt();

    int serial_cr = 0;
    int escape = 0;
    int discard_serial_line = 0;
    for (;;) {
        xhci_poll();
        net_poll();
        char msg[160];
        if (usbvol_poll(msg, sizeof(msg))) {
            serial_printf("[USB ] %s\n", msg);
        }
        while (term_out_pop_char(&ch)) {
            char text[2] = { ch, '\0' };
            console_print(text, NULL);
        }
        if (g_foreground && !term_get_fg_pid()) {
            g_foreground = 0;
            g_input_len = 0;
            console_prompt();
        }
        while (ps2_has_key())
            console_key((unsigned char)ps2_getchar());

        int c;
        while ((c = serial_try_getc()) != -1) {
            if (c == -2) {
                g_input_len = 0;
                discard_serial_line = 1;
                serial_cr = 0;
                escape = 0;
                console_print("\nSerielle Eingabe verloren; Zeile verworfen. Bitte Eingabetaste druecken.\n", NULL);
                continue;
            }
            if (discard_serial_line) {
                if (c == '\r' || c == '\n') {
                    discard_serial_line = 0;
                    serial_cr = (c == '\r');
                    if (!term_get_fg_pid()) console_prompt();
                }
                continue;
            }
            if (escape == 1) {
                escape = (c == '[' || c == 'O') ? 2 : 0;
                continue;
            }
            if (escape == 2) {
                if (c >= 0x40 && c <= 0x7e) escape = 0;
                continue;
            }
            if (c == 27) { escape = 1; continue; }
            if (c == '\n' && serial_cr) { serial_cr = 0; continue; }
            serial_cr = (c == '\r');
            console_key((unsigned char)(c == '\r' ? '\n' : c));
        }
        sched_sleep_ms(10);
    }
}
