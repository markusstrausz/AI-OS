#pragma once

#include <stdint.h>

typedef void (*ShellPrintFn)(const char *text, void *ctx);
typedef void (*ShellOpenAppFn)(const char *app_name, const char *arg, void *ctx);

typedef struct {
    char cwd[128];
    ShellPrintFn print;
    ShellOpenAppFn open_app;
    void *ctx;
} ShellState;

void shell_init(ShellState *st, ShellPrintFn print_fn, ShellOpenAppFn open_fn, void *ctx);
void shell_exec(ShellState *st, const char *cmdline);
