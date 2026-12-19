#ifndef AIOS_TLS_H
#define AIOS_TLS_H

#include <stddef.h>
#include <stdint.h>

typedef struct TlsConn TlsConn;

TlsConn *tls_connect(int tcp_sock, const char *sni_host, int *err_out);
int      tls_send(TlsConn *c, const void *data, size_t len);
int      tls_recv(TlsConn *c, void *buf, size_t cap);
void     tls_close(TlsConn *c);

const char *tls_cipher_name(const TlsConn *c);
const char *tls_peer_cn(const TlsConn *c);

#endif
