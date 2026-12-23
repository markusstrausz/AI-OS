#ifndef AIOS_STREAM_H
#define AIOS_STREAM_H

#include <stddef.h>
#include <stdint.h>

/* Byte streams for user programs: plain TCP or authenticated TLS. */
#define STREAM_TIMEOUT (-2)   /* stream_recv: nothing arrived yet, try again */

int  stream_open(uint32_t pid, const char *host, uint16_t port, int use_tls);
int  stream_send(uint32_t pid, int id, const void *data, size_t len);
int  stream_recv(uint32_t pid, int id, void *buf, size_t cap, uint32_t timeout_ms); /* 0: end */
void stream_close(uint32_t pid, int id);
void stream_init(void);
void stream_reap(void);       /* closes streams left behind by dead processes */

#endif
