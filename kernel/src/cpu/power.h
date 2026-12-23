#pragma once

void power_set_hook(void (*fn)(void)); /* called before power off and restart, e.g. to save */
void sys_reboot(void);
void sys_shutdown(void);
