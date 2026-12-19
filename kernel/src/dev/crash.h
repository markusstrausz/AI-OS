#pragma once

#include <stddef.h>
#include <stdint.h>
#include "cpu/idt.h"

#define CRASH_MAX_RECORDS 16

typedef struct {
    uint32_t id;
    uint32_t pid;
    uint8_t  vector;
    char     task_name[24];
    char     exc_name[36];
    uint64_t err_code;
    uint64_t rip;
    uint64_t rsp;
    uint64_t cr2;
    uint64_t uptime_ms;
} CrashRecord;

void crash_record_user_fault(const InterruptFrame *frame, const char *exc_name, uint64_t cr2);
int  crash_count(void);
const CrashRecord *crash_get(int index);
void crash_clear(void);
int  crash_save_report(const char *vfs_path);

/* Spawns a real isolated Ring-3 test process that triggers a hardware CPU exception:
 * kind: 0 = Page Fault (#PF), 1 = Divide Error (#DE 1/0), 2 = Invalid Opcode (#UD) */
int  crash_trigger_test(int kind);
