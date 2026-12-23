#include "net/httpd.h"
#include "net/net.h"
#include "drivers/serial.h"
#include "fs/vfs.h"
#include "lib/kstring.h"
#include "sched/sched.h"

static volatile int      g_httpd_run = 0;
static int               g_httpd_pid = -1;
static int               g_httpd_sock = -1;
static uint16_t          g_httpd_port = 8080;
static volatile uint64_t g_httpd_reqs = 0;

static int ends_ci(const char *s, const char *sfx)
{
    size_t ls = kstrlen(s), lf = kstrlen(sfx);
    if (ls < lf) return 0;
    const char *p = s + ls - lf;
    for (size_t i = 0; i < lf; ++i) {
        char a = p[i], b = sfx[i];
        if (a >= 'A' && a <= 'Z') a += 32;
        if (b >= 'A' && b <= 'Z') b += 32;
        if (a != b) return 0;
    }
    return 1;
}

static const char *mime_for(const char *path)
{
    if (ends_ci(path, ".html") || ends_ci(path, ".htm")) return "text/html";
    if (ends_ci(path, ".bmp")) return "image/bmp";
    if (ends_ci(path, ".css")) return "text/css";
    if (ends_ci(path, ".js"))  return "application/javascript";
    return "text/plain";
}

static void serve_client(int cs)
{
    char req[1024];
    int n = net_tcp_recv(cs, req, sizeof(req) - 1, 1000);
    if (n <= 0) {
        net_tcp_close(cs);
        return;
    }
    req[n] = '\0';

    char uri[128] = "/";
    if (kstrncmp(req, "GET ", 4) == 0) {
        const char *p = req + 4;
        size_t i = 0;
        while (*p && *p != ' ' && *p != '\r' && *p != '\n' && *p != '?' && i + 1 < sizeof(uri)) {
            uri[i++] = *p++;
        }
        uri[i] = '\0';
    }

    const void *data = 0;
    size_t sz = 0;
    char path[160] = "/home/welcome.html";
    if (kstrcmp(uri, "/") == 0) {
        if (vfs_read_file("/disk/index.html", &data, &sz) == 0 && data) {
            kstrncpy(path, "/disk/index.html", sizeof(path));
        } else if (vfs_read_file("/home/page.html", &data, &sz) == 0 && data) {
            kstrncpy(path, "/home/page.html", sizeof(path));
        } else {
            (void)vfs_read_file("/home/welcome.html", &data, &sz);
        }
    } else if (uri[0] == '/') {
        if (kstrncmp(uri, "/disk/", 6) == 0 || kstrncmp(uri, "/home/", 6) == 0 || kstrncmp(uri, "/ramdisk/", 9) == 0) {
            kstrncpy(path, uri, sizeof(path));
            (void)vfs_read_file(path, &data, &sz);
        } else {
            ksnprintf(path, sizeof(path), "/disk%s", uri);
            if (vfs_read_file(path, &data, &sz) != 0 || !data) {
                ksnprintf(path, sizeof(path), "/home%s", uri);
                (void)vfs_read_file(path, &data, &sz);
            }
        }
    }

    char hdr[256];
    if (data && sz > 0) {
        ksnprintf(hdr, sizeof(hdr),
                  "HTTP/1.0 200 OK\r\nServer: MariniOS/1.0\r\nContent-Type: %s\r\n"
                  "Content-Length: %llu\r\nX-Content-Type-Options: nosniff\r\n"
                  "Cache-Control: no-store\r\nConnection: close\r\n\r\n",
                  mime_for(path), (unsigned long long)sz);
        net_tcp_send(cs, hdr, kstrlen(hdr));
        net_tcp_send(cs, data, sz);
    } else {
        static const char body404[] = "<h1>404 Not Found</h1><p>MariniOS httpd</p>";
        ksnprintf(hdr, sizeof(hdr),
                  "HTTP/1.0 404 Not Found\r\nServer: MariniOS/1.0\r\nContent-Type: text/html\r\n"
                  "Content-Length: %llu\r\nX-Content-Type-Options: nosniff\r\n"
                  "Cache-Control: no-store\r\nConnection: close\r\n\r\n",
                  (unsigned long long)(sizeof(body404) - 1));
        net_tcp_send(cs, hdr, kstrlen(hdr));
        net_tcp_send(cs, body404, sizeof(body404) - 1);
    }
    ++g_httpd_reqs;
    net_tcp_close(cs);
}

static void httpd_task(void *arg)
{
    (void)arg;
    while (g_httpd_run) {
        int cs = net_tcp_accept(g_httpd_sock, 150);
        if (cs >= 0) {
            serve_client(cs);
        } else {
            sched_sleep_ms(20);
        }
    }
    if (g_httpd_sock >= 0) {
        net_tcp_close(g_httpd_sock);
        g_httpd_sock = -1;
    }
    g_httpd_pid = -1;
    sched_exit();
}

int httpd_start(uint16_t port)
{
    if (g_httpd_run) return 0;
    if (port == 0) port = 8080;
    int ls = net_tcp_listen(port);
    if (ls < 0) return -1;
    g_httpd_sock = ls;
    g_httpd_port = port;
    g_httpd_run  = 1;
    g_httpd_pid  = sched_spawn_kernel("httpd", httpd_task, NULL);
    if (g_httpd_pid < 0) {
        g_httpd_run = 0;
        net_tcp_close(ls);
        g_httpd_sock = -1;
        return -1;
    }
    serial_printf("[HTTPD] Listening on port %u (PID %d)\n", (unsigned)port, g_httpd_pid);
    return g_httpd_pid;
}

void httpd_stop(void)
{
    g_httpd_run = 0;
    if (g_httpd_sock >= 0) {
        net_tcp_close(g_httpd_sock);
        g_httpd_sock = -1;
    }
}

int      httpd_is_running(void) { return g_httpd_run; }
uint16_t httpd_port(void)       { return g_httpd_port; }
uint64_t httpd_requests(void)   { return g_httpd_reqs; }
