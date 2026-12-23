#include "net/stream.h"
#include "net/net.h"
#include "net/tls.h"
#include "lib/kstring.h"
#include "lib/sync.h"
#include "sched/sched.h"

#define MAX_STREAMS 12

typedef enum { ST_FREE = 0, ST_OPENING, ST_OPEN, ST_ORPHAN } StreamState;

typedef struct {
    volatile StreamState state;
    uint32_t pid;
    int      sock;            /* -1 while connecting */
    TlsConn *tls;
} Stream;

static Stream g_streams[MAX_STREAMS];
static Spinlock g_stream_lock = {0};

/* Runs while the dying task is being torn down: only mark, never block */
static void stream_on_exit(uint32_t pid)
{
    for (int i = 0; i < MAX_STREAMS; ++i)
        if (g_streams[i].state != ST_FREE && g_streams[i].pid == pid)
            g_streams[i].state = ST_ORPHAN;
}

void stream_init(void)
{
    kmemset(g_streams, 0, sizeof(g_streams));
    sched_register_exit_hook(stream_on_exit);
}

static void release(Stream *s)
{
    TlsConn *tls = s->tls;
    int sock = s->sock;
    s->tls = 0;
    s->sock = -1;
    if (tls) tls_close(tls);
    if (sock >= 0) net_tcp_close(sock);
    s->state = ST_FREE;
}

void stream_reap(void)
{
    for (int i = 0; i < MAX_STREAMS; ++i) {
        uint64_t f = spinlock_acquire(&g_stream_lock);
        int mine = (g_streams[i].state == ST_ORPHAN);
        if (mine) { g_streams[i].state = ST_OPENING; g_streams[i].pid = 0; }
        spinlock_release(&g_stream_lock, f);
        if (mine) release(&g_streams[i]);
    }
}

static Stream *get(uint32_t pid, int id)
{
    if (id < 0 || id >= MAX_STREAMS || g_streams[id].state != ST_OPEN || g_streams[id].pid != pid)
        return 0;
    return &g_streams[id];
}

int stream_open(uint32_t pid, const char *host, uint16_t port, int use_tls)
{
    uint32_t ip = 0;
    if (!host[0] || port == 0) return -1;

    int id = -1;
    uint64_t f = spinlock_acquire(&g_stream_lock);
    for (int i = 0; i < MAX_STREAMS && id < 0; ++i)
        if (g_streams[i].state == ST_FREE) id = i;
    if (id >= 0) {
        g_streams[id].state = ST_OPENING;
        g_streams[id].pid   = pid;
        g_streams[id].sock  = -1;
        g_streams[id].tls   = 0;
    }
    spinlock_release(&g_stream_lock, f);
    if (id < 0) return -7;
    Stream *s = &g_streams[id];

    int err = 0;
    if (net_dns_resolve(host, &ip) != 0) err = -2;
    for (int tls13 = 1; err == 0; tls13 = 0) {
        s->sock = net_tcp_connect(ip, port, 5000);
        if (s->sock < 0) { err = -5; break; }
        if (!use_tls) break;
        int terr = 0;
        s->tls = tls_connect_ex(s->sock, host, tls13, &terr);
        if (s->tls) break;
        net_tcp_close(s->sock);
        s->sock = -1;
        if (terr == TLS_ERR_RETRY12 && tls13) continue;
        err = (terr == TLS_ERR_CERT) ? NET_HTTP_ERR_CERT : -6;
    }
    if (err) { release(s); return err; }
    s->state = ST_OPEN;
    return id;
}

int stream_send(uint32_t pid, int id, const void *data, size_t len)
{
    Stream *s = get(pid, id);
    if (!s) return -1;
    return s->tls ? tls_send(s->tls, data, len) : net_tcp_send(s->sock, data, len);
}

int stream_recv(uint32_t pid, int id, void *buf, size_t cap, uint32_t timeout_ms)
{
    Stream *s = get(pid, id);
    if (!s) return -1;
    if (s->tls) {
        if (!tls_readable(s->tls, timeout_ms)) return STREAM_TIMEOUT;
        return tls_recv(s->tls, buf, cap);
    }
    return net_tcp_recv(s->sock, buf, cap, timeout_ms); /* -2 on timeout */
}

void stream_close(uint32_t pid, int id)
{
    Stream *s = get(pid, id);
    if (s) release(s);
}
