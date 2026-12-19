#include "userlib.h"

void _start(void)
{
    uint64_t pid = sys_getpid();
    for (uint64_t i = 1; i <= 5; ++i) {
        u_puts("[counter.elf PID=");
        u_put_uint(pid);
        u_puts("] step ");
        u_put_uint(i);
        u_puts("/5\n");
        sys_sleep(150);
    }
    sys_exit(0);
}
