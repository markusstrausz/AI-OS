#include "userlib.h"

void _start(void)
{
    uint64_t pid = sys_getpid();
    u_puts("[hello.elf Ring-3] Hallo aus Userland! PID=");
    u_put_uint(pid);
    u_puts(", Uptime=");
    u_put_uint(sys_uptime());
    u_puts(" ms\n");
    sys_sleep(40);
    u_puts("[hello.elf Ring-3] Beende sauber mit sys_exit(0).\n");
    sys_exit(0);
}
