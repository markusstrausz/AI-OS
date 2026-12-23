#ifndef AIOS_TLS_H
#define AIOS_TLS_H

#include <stddef.h>
#include <stdint.h>

typedef struct TlsConn TlsConn;

TlsConn *tls_connect(int tcp_sock, const char *sni_host, int *err_out);
/* allow_tls13 = 0 offers TLS 1.2 only; use it on a new socket after TLS_ERR_RETRY12 */
TlsConn *tls_connect_ex(int tcp_sock, const char *sni_host, int allow_tls13, int *err_out);
int      tls_readable(TlsConn *c, uint32_t timeout_ms); /* 1: tls_recv() has something to report */
int      tls_send(TlsConn *c, const void *data, size_t len);
int      tls_recv(TlsConn *c, void *buf, size_t cap);
void     tls_close(TlsConn *c);

const char *tls_cipher_name(const TlsConn *c);
const char *tls_peer_cn(const TlsConn *c);
const char *tls_last_error(void); /* reason for the most recent tls_connect() failure */

/* err_out value of tls_connect() when the server could not be authenticated */
#define TLS_ERR_CERT (-20)
#define TLS_ERR_RETRY12 (-22) /* server wants another TLS 1.3 key share: reconnect with TLS 1.2 */

#endif
