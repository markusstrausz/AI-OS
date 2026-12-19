#ifndef AIOS_HTTPD_H
#define AIOS_HTTPD_H

#include <stdint.h>

int      httpd_start(uint16_t port);
void     httpd_stop(void);
int      httpd_is_running(void);
uint16_t httpd_port(void);
uint64_t httpd_requests(void);

#endif
