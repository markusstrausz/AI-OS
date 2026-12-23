#ifndef AIOS_SCHED_H
#define AIOS_SCHED_H

#include <stdint.h>
#include "../cpu/idt.h"

#define MAX_TASKS 32

typedef enum {
    TASK_UNUSED = 0,
    TASK_CREATED,
    TASK_READY,
    TASK_RUNNING,
    TASK_SLEEPING,
    TASK_BLOCKED = TASK_SLEEPING,
    TASK_TERMINATING,
    TASK_TERMINATED,
    TASK_DEAD = TASK_TERMINATED
} TaskState;

typedef void (*TaskEntry)(void *arg);
typedef void (*SchedExitHook)(uint32_t pid);

typedef struct {
    uint32_t  pid;
    uint16_t  uid;
    uint16_t  gid;
    char      name[24];
    TaskState state;
    uint64_t  rsp;
    uint64_t  kstack_base;
    uint64_t  kstack_top;
    uint64_t  cr3;
    uint64_t  wake_tick;
    uint64_t  ticks_run;
    uint64_t  mem_bytes;
    uint64_t  heap_start;
    uint64_t  heap_end;
    int       is_user;
    int       protected;
    uint64_t  cpu_percent;
    uint8_t   priority;    /* 0=low, 1=normal, 2=high, 3=realtime */
    uint8_t   dyn_prio;    /* effective priority after aging */
    uint8_t   wait_ticks;  /* ticks waiting in READY queue for aging */
    uint8_t   fx_state[512] __attribute__((aligned(16)));
} Task;

void     sched_init(void);
int      sched_spawn_kernel(const char *name, TaskEntry entry, void *arg);
int      sched_spawn_user(const char *name, uint64_t entry_rip, uint64_t user_rsp, uint64_t cr3);
int      sched_spawn_user_args(const char *name, uint64_t entry_rip, uint64_t user_rsp, uint64_t cr3,
                               uint64_t rdi_arg, uint64_t rsi_arg);
uint64_t sched_schedule(InterruptFrame *frame);
uint64_t sched_abort_current_from_irq(InterruptFrame *frame);
void     sched_yield(void);
void     sched_sleep_ms(uint64_t ms);
void     sched_exit(void) __attribute__((noreturn));
void     sched_mark_current_dead(void);
int      sched_kill(uint32_t pid);
int      sched_request_exit(uint32_t pid);
int      sched_force_kill(uint32_t pid);
void     sched_reap_dead(void);
void     sched_set_mem(uint32_t pid, uint64_t mem_bytes);
int      sched_set_priority(uint32_t pid, uint8_t priority);
uint32_t sched_current_pid(void);
uint16_t sched_current_uid(void);
uint16_t sched_current_gid(void);
Task    *sched_current_task(void);
int      sched_is_pid_alive(uint32_t pid);
void     sched_register_exit_hook(SchedExitHook hook);
int      sched_snapshot(Task *out_tasks, int max_out);
int      sched_is_active(void);

#endif
