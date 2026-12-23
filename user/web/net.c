#include "web.h"

#define MAX_BODY    (30u << 20)
#define MAX_HOPS    10
#define IDLE_MS     25000
#define POOL        6
#define ERR_CANCEL  (-100)

int (*g_net_pump)(void) = 0;
char *gunzip(const char *s, size_t n, size_t *out_n); /* image.c */

/* --- URLs --- */
typedef struct {
    char scheme[8];
    char host[256];
    int  port;
    const char *path;       /* starts with '/' or is empty; includes the query */
} Url;

static size_t scheme_len(const char *s)
{
    size_t n = 0;
    if (!(lc(s[0]) >= 'a' && lc(s[0]) <= 'z')) return 0;
    while (is_alnum(s[n]) || s[n] == '+' || s[n] == '-' || s[n] == '.') ++n;
    return s[n] == ':' ? n : 0;
}

static int url_split(Url *u, const char *s)
{
    memset(u, 0, sizeof(*u));
    int tls = istarts(s, "https://");
    if (!tls && !istarts(s, "http://")) return -1;
    strcpy(u->scheme, tls ? "https" : "http");
    s += tls ? 8 : 7;
    const char *end = s;
    while (*end && *end != '/' && *end != '?' && *end != '#') ++end;
    for (const char *p = s; p < end; ++p) if (*p == '@') s = p + 1; /* drop user info */
    size_t n = 0;
    while (s < end && *s != ':') {
        char c = (char)lc(*s++);
        if (n + 1 >= sizeof(u->host) || !(is_alnum(c) || c == '-' || c == '.' || c == '_')) return -1;
        u->host[n++] = c;
    }
    u->port = tls ? 443 : 80;
    if (*s == ':' && s + 1 < end) {
        int v = 0;
        for (++s; s < end; ++s) { if (!is_digit(*s) || v > 65535) return -1; v = v * 10 + (*s - '0'); }
        if (v < 1 || v > 65535) return -1;
        u->port = v;
    }
    u->path = end;
    return n ? 0 : -1;
}

void url_host(const char *url, char *out, size_t cap)
{
    Url u;
    if (url_split(&u, url) == 0) snprintf(out, cap, "%s", u.host);
    else snprintf(out, cap, "%s", istarts(url, "file:") ? "Datei" : "");
}

int url_is_secure(const char *url) { return istarts(url, "https://"); }

/* Removes "." and ".." segments from a path (query untouched) */
static void clean_path(char *p)
{
    char *q = p, *w = p;
    while (*q && *q != '?' && *q != '#') {
        if (q[0] == '/' && q[1] == '.' && (q[2] == '/' || !q[2] || q[2] == '?' || q[2] == '#')) {
            q += 2;
            if (*q != '/') *w++ = '/';
        } else if (q[0] == '/' && q[1] == '.' && q[2] == '.' && (q[3] == '/' || !q[3] || q[3] == '?' || q[3] == '#')) {
            q += 3;
            while (w > p && *--w != '/') {}
            if (*q != '/') *w++ = '/';
        } else {
            *w++ = *q++;
        }
    }
    memmove(w, q, strlen(q) + 1);
}

/* --- Host names with umlauts (IDNA, punycode) --- */
static uint32_t puny_adapt(uint32_t d, uint32_t n, int first)
{
    uint32_t k = 0;
    d = first ? d / 700 : d / 2;
    d += d / n;
    while (d > 455) { d /= 35; k += 36; }
    return k + 36 * d / (d + 38);
}

/* Appends one label (UTF-8, lower case) */
static void puny_label(Buf *b, const char *s, size_t len)
{
    uint32_t cp[64];
    int n = 0, h = 0, basic, plain = 1;
    for (const char *p = s; p < s + len && n < 64; ) { cp[n] = utf8_next(&p, s + len); if (cp[n] >= 128) plain = 0; ++n; }
    if (plain) { buf_add(b, s, len); return; }
    buf_str(b, "xn--");
    for (int i = 0; i < n; ++i) if (cp[i] < 128) { buf_ch(b, (char)cp[i]); ++h; }
    basic = h;
    if (h) buf_ch(b, '-');
    uint32_t c = 128, delta = 0, bias = 72;
    while (h < n) {
        uint32_t m = 0xFFFFFFFFu;
        for (int i = 0; i < n; ++i) if (cp[i] >= c && cp[i] < m) m = cp[i];
        delta += (m - c) * (uint32_t)(h + 1);
        c = m;
        for (int i = 0; i < n; ++i) {
            if (cp[i] < c) ++delta;
            if (cp[i] != c) continue;
            uint32_t q = delta;
            for (uint32_t k = 36; ; k += 36) {
                uint32_t t = k <= bias ? 1 : k >= bias + 26 ? 26 : k - bias;
                if (q < t) break;
                uint32_t d = t + (q - t) % (36 - t);
                buf_ch(b, (char)(d < 26 ? 'a' + d : '0' + d - 26));
                q = (q - t) / (36 - t);
            }
            buf_ch(b, (char)(q < 26 ? 'a' + q : '0' + q - 26));
            bias = puny_adapt(delta, (uint32_t)(h + 1), h == basic);
            delta = 0;
            ++h;
        }
        ++delta;
        ++c;
    }
}

static int hexv(int c) { c = lc(c); return is_digit(c) ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }

/* Rewrites the host of "scheme://host..." or "//host..." in place */
static int host_to_ascii(char *url, size_t cap)
{
    char *h = strstr(url, "//");
    if (!h) return 0;
    h += 2;
    char *e = h, *at = h;
    while (*e && *e != '/' && *e != '?' && *e != '#') { if (*e == '@') at = e + 1; ++e; }
    h = at;
    int odd = 0;
    for (char *p = h; p < e; ++p) if (*p == '%') odd = 1;
    if (!odd) return 0;
    Buf u = {0}, o = {0};
    for (char *p = h; p < e; ++p) {
        if (*p == '%' && e - p > 2 && hexv(p[1]) >= 0 && hexv(p[2]) >= 0) { buf_ch(&u, (char)(hexv(p[1]) * 16 + hexv(p[2]))); p += 2; }
        else buf_ch(&u, (char)lc(*p));
    }
    Buf low = {0};
    for (const char *p = u.p, *z = u.p + u.len; p < z; ) {
        uint32_t c = utf8_next(&p, z);
        if (c >= 0xC0 && c <= 0xDE && c != 0xD7) c += 32;                       /* Latin-1 capitals */
        else if ((c >= 0x391 && c <= 0x3A9) || (c >= 0x410 && c <= 0x42F)) c += 32; /* Greek, Cyrillic */
        else if (c == 0x3002 || c == 0xFF0E) c = '.';
        if (c == '/' || c == '?' || c == '#' || c == '@' || c <= 32) { buf_free(&u); buf_free(&low); return -1; }
        buf_utf8(&low, c);
    }
    for (const char *p = low.p; p && *p; ) {
        const char *z = p;
        while (*z && *z != '.' && *z != ':') ++z;
        puny_label(&o, p, (size_t)(z - p));
        if (*z == ':') { buf_str(&o, z); break; }
        if (*z) buf_ch(&o, *z++);
        p = z;
    }
    size_t tail = strlen(e), front = (size_t)(h - url);
    int ok = front + o.len + tail < cap;
    if (ok) { memmove(h + o.len, e, tail + 1); if (o.len) memcpy(h, o.p, o.len); }
    buf_free(&u);
    buf_free(&low);
    buf_free(&o);
    return ok ? 0 : -1;
}

void url_display(char *out, size_t cap, const char *url)
{
    Buf b = {0};
    const char *h = strstr(url, "://"), *e;
    if (!h || !strstr(url, "xn--")) { snprintf(out, cap, "%s", url); return; }
    h += 3;
    for (e = h; *e && *e != '/' && *e != '?' && *e != '#'; ++e) {}
    buf_add(&b, url, (size_t)(h - url));
    for (const char *p = h; p < e; ) {
        const char *z = p;
        while (z < e && *z != '.') ++z;
        uint32_t cp[64];
        int n = 0, ok = 0;
        if (z - p > 4 && z - p < 64 && !strncmp(p, "xn--", 4)) {
            const char *q = p + 4, *dash = 0;
            for (const char *k = q; k < z; ++k) if (*k == '-') dash = k;
            for (const char *k = q; dash && k < dash; ++k) cp[n++] = (uint8_t)*k;
            if (dash) q = dash + 1;
            uint32_t c = 128, i = 0, bias = 72;
            ok = 1;
            while (q < z && ok && n < 63) {
                uint32_t old = i, w = 1;
                for (uint32_t k = 36; ; k += 36) {
                    if (q >= z || k > 400) { ok = 0; break; }
                    int ch = *q++;
                    uint32_t d = is_digit(ch) ? (uint32_t)(ch - '0' + 26) : (uint32_t)(ch - 'a');
                    if (d > 35 || w > 0x1000000u) { ok = 0; break; }
                    i += d * w;
                    uint32_t t = k <= bias ? 1 : k >= bias + 26 ? 26 : k - bias;
                    if (d < t) break;
                    w *= 36 - t;
                }
                if (!ok) break;
                bias = puny_adapt(i - old, (uint32_t)n + 1, old == 0);
                c += i / (uint32_t)(n + 1);
                i %= (uint32_t)(n + 1);
                for (int k = n; k > (int)i; --k) cp[k] = cp[k - 1];
                cp[i++] = c;
                ++n;
                if (c < 0xDF || c > 0xFF) ok = 0; /* other scripts could imitate a known name: keep xn-- */
            }
        }
        if (ok) for (int k = 0; k < n; ++k) buf_utf8(&b, cp[k]); else buf_add(&b, p, (size_t)(z - p));
        if (z < e) buf_ch(&b, '.');
        p = z < e ? z + 1 : e;
    }
    buf_str(&b, e);
    snprintf(out, cap, "%s", b.p);
    buf_free(&b);
}

int url_resolve(char out[URL_MAX], const char *base, const char *ref)
{
    char r[URL_MAX], tmp[URL_MAX * 2];
    size_t n = 0;
    while (is_ws(*ref)) ++ref;
    for (const char *p = ref; *p; ++p) {         /* trim, drop newlines, escape blanks and non-ASCII */
        uint8_t c = (uint8_t)*p;
        if (c == '\n' || c == '\r' || c == '\t') continue;
        if (n + 4 >= sizeof(r)) return -1;
        if (c <= 32 || c >= 127 || c == '"' || c == '<' || c == '>') { snprintf(r + n, 4, "%%%02X", c); n += 3; }
        else r[n++] = (char)c;
    }
    while (n >= 3 && !strncmp(r + n - 3, "%20", 3)) n -= 3;
    r[n] = '\0';
    if (istarts(r, "http:") || istarts(r, "https:") || !strncmp(r, "//", 2)) {
        if (host_to_ascii(r, sizeof(r))) return -1;
        n = strlen(r);
    }

    size_t sl = scheme_len(r), bl;
    if (sl) {
        if (!istarts(r, "http:") && !istarts(r, "https:") && !istarts(r, "file:") && !istarts(r, "about:") && !istarts(r, "data:"))
            return -1;
        if (n >= URL_MAX) return -1;
        strcpy(out, r);
        if (istarts(r, "http")) {
            char *path = out + sl + 3;
            if (strncmp(out + sl, "://", 3)) return -1;
            while (*path && *path != '/' && *path != '?' && *path != '#') { *path = (char)lc(*path); ++path; }
            if (*path == '/') clean_path(path);
        }
        return 0;
    }
    if (!base || !(bl = scheme_len(base))) return -1;
    if (r[0] == '#') {
        size_t k = 0;
        while (base[k] && base[k] != '#') ++k;
        snprintf(tmp, sizeof(tmp), "%s", base);
        snprintf(tmp + k, sizeof(tmp) - k, "%s", r);
    } else if (!strncmp(r, "//", 2)) {
        snprintf(tmp, sizeof(tmp), "%s", base);
        snprintf(tmp + bl + 1, sizeof(tmp) - bl - 1, "%s", r);
    } else {
        if (strncmp(base + bl, "://", 3)) return -1;
        size_t auth = bl + 3, end;
        while (base[auth] && base[auth] != '/' && base[auth] != '?' && base[auth] != '#') ++auth;
        end = auth;
        while (base[end] && base[end] != '?' && base[end] != '#') ++end;
        snprintf(tmp, sizeof(tmp), "%s", base);
        if (r[0] == '/') {
            snprintf(tmp + auth, sizeof(tmp) - auth, "%s", r);
        } else if (r[0] == '?' || !r[0]) {
            if (!r[0]) while (base[end] && base[end] != '#') ++end;
            snprintf(tmp + end, sizeof(tmp) - end, "%s", r);
        } else {
            size_t k = end;
            while (k > auth && base[k - 1] != '/') --k;
            snprintf(tmp + k, sizeof(tmp) - k, "%s%s", k == auth ? "/" : "", r);
        }
        if (tmp[auth] == '/') clean_path(tmp + auth);
    }
    if (strlen(tmp) >= URL_MAX) return -1;
    strcpy(out, tmp);
    return 0;
}

void url_encode(Buf *b, const char *s)
{
    for (; *s; ++s) {
        uint8_t c = (uint8_t)*s;
        if (is_alnum(c) || c == '-' || c == '_' || c == '.' || c == '*') buf_ch(b, (char)c);
        else if (c == ' ') buf_ch(b, '+');
        else {
            char h[4];
            if (c == '\n' && (b->len == 0 || b->p[b->len - 1] != 'D')) buf_str(b, "%0D");
            snprintf(h, sizeof(h), "%%%02X", c);
            buf_str(b, h);
        }
    }
}

/* --- Cookies: kept in memory for this session only --- */
typedef struct Cookie {
    struct Cookie *next;
    char *name, *value, *domain, *path;
    int host_only, secure, http_only;
} Cookie;
static Cookie *g_cookies;
static int g_n_cookies;

static int domain_match(const char *host, const char *dom)
{
    size_t h = strlen(host), d = strlen(dom);
    return h >= d && !strcmp(host + h - d, dom) && (h == d || host[h - d - 1] == '.');
}

/* Reject cookies for whole registries: "de", "co.uk", "com.au", "github.io" ... */
static int is_public_suffix(const char *d)
{
    static const char *const known[] = { "github.io", "gitlab.io", "pages.dev", "workers.dev", "netlify.app", "vercel.app",
        "herokuapp.com", "blogspot.com", "web.app", "firebaseapp.com", "cloudfront.net", "azurewebsites.net", "appspot.com", 0 };
    static const char *const second[] = { "co", "com", "org", "net", "gov", "edu", "ac", "or", "ne", "go", "gob", "nom", "mil", 0 };
    const char *dot = strchr(d, '.');
    if (!dot) return 1;
    for (int i = 0; known[i]; ++i) if (!strcmp(d, known[i])) return 1;
    if (strchr(dot + 1, '.') || strlen(dot + 1) != 2) return 0;
    for (int i = 0; second[i]; ++i)
        if (strlen(second[i]) == (size_t)(dot - d) && !strncmp(d, second[i], (size_t)(dot - d))) return 1;
    return 0;
}

static int is_ip(const char *h) { for (; *h; ++h) if (!is_digit(*h) && *h != '.') return 0; return 1; }

static void cookie_drop(Cookie **at)
{
    Cookie *c = *at;
    *at = c->next;
    free(c->name); free(c->value); free(c->domain); free(c->path); free(c);
    --g_n_cookies;
}

static char *dupn(const char *s, size_t n)
{
    char *p = (char *)xmalloc(n + 1);
    memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

static void cookie_set(const Url *u, const char *line, int script)
{
    const char *semi = line, *eq = strchr(line, '=');
    while (*semi && *semi != ';') ++semi;
    if (!eq || eq > semi || eq == line || semi - line > 4096) return;
    const char *ve = semi;
    while (ve > eq + 1 && is_ws(ve[-1])) --ve;

    char dom[256] = "", path[256] = "";
    int secure = 0, http_only = 0, del = 0, is_tls = !strcmp(u->scheme, "https");
    for (const char *p = semi; *p == ';'; ) {
        ++p;
        while (is_ws(*p)) ++p;
        const char *e = p;
        while (*e && *e != ';') ++e;
        const char *v = p;
        while (v < e && *v != '=') ++v;
        size_t vl = v < e ? (size_t)(e - v - 1) : 0;
        if (v < e) ++v;
        if (istarts(p, "domain=") && vl < sizeof(dom)) {
            if (*v == '.') { ++v; --vl; }
            for (size_t i = 0; i < vl; ++i) dom[i] = (char)lc(v[i]);
            dom[vl] = '\0';
        } else if (istarts(p, "path=") && vl < sizeof(path) && *v == '/') {
            memcpy(path, v, vl); path[vl] = '\0';
        } else if (istarts(p, "httponly")) {
            http_only = 1;
        } else if (istarts(p, "secure")) {
            secure = 1;
        } else if (istarts(p, "max-age=")) {
            del = (*v == '-' || atoi(v) == 0);
        } else if (istarts(p, "expires=")) { /* only used to recognise deletion */
            for (const char *q = v; q + 4 <= e; ++q)
                if (is_digit(q[0]) && is_digit(q[1]) && is_digit(q[2]) && is_digit(q[3])) { del = atoi(q) < 2000; break; }
        }
        p = e;
    }
    int host_only = !dom[0] || !strcmp(dom, u->host);
    if (dom[0] && (!domain_match(u->host, dom) || is_ip(u->host) || (is_public_suffix(dom) && strcmp(dom, u->host)))) return;
    if ((secure && !is_tls) || (http_only && script)) return;
    if (istarts(line, "__Secure-") && !(secure && is_tls)) return;
    if (istarts(line, "__Host-") && !(secure && is_tls && !dom[0] && !strcmp(path, "/"))) return;
    if (dom[0]) host_only = 0; else snprintf(dom, sizeof(dom), "%s", u->host);
    if (!path[0]) {
        size_t n = 0, last = 0;
        while (u->path[n] && u->path[n] != '?' && n + 1 < sizeof(path)) { path[n] = u->path[n]; if (path[n] == '/') last = n; ++n; }
        path[last ? last : 1] = '\0';
        path[0] = '/';
    }
    size_t nl = (size_t)(eq - line);
    for (Cookie **c = &g_cookies; *c; c = &(*c)->next)
        if (strlen((*c)->name) == nl && !strncmp((*c)->name, line, nl) && !strcmp((*c)->domain, dom) && !strcmp((*c)->path, path)) {
            if (((*c)->secure && !is_tls) || ((*c)->http_only && script)) return;
            cookie_drop(c);
            break;
        }
    if (del) return;
    if (g_n_cookies >= 300) { Cookie **c = &g_cookies; while ((*c)->next) c = &(*c)->next; cookie_drop(c); }
    Cookie *c = (Cookie *)xmalloc(sizeof(Cookie));
    c->name = dupn(line, nl);
    c->value = dupn(eq + 1, (size_t)(ve - eq - 1));
    c->domain = dupn(dom, strlen(dom));
    c->path = dupn(path, strlen(path));
    c->host_only = host_only;
    c->secure = secure;
    c->http_only = http_only;
    c->next = g_cookies;
    g_cookies = c;
    ++g_n_cookies;
}

static void cookie_header(Buf *b, const Url *u, int script)
{
    int any = 0;
    for (Cookie *c = g_cookies; c; c = c->next) {
        size_t pl = strlen(c->path);
        if (c->host_only ? strcmp(u->host, c->domain) != 0 : !domain_match(u->host, c->domain)) continue;
        if ((c->secure && strcmp(u->scheme, "https")) || (script && c->http_only)) continue;
        const char *path = u->path[0] == '/' ? u->path : "/";
        if (strncmp(path, c->path, pl) || !(c->path[pl - 1] == '/' || !path[pl] || path[pl] == '/' || path[pl] == '?')) continue;
        buf_str(b, any ? "; " : script ? "" : "Cookie: ");
        buf_str(b, c->name); buf_ch(b, '='); buf_str(b, c->value);
        any = 1;
    }
    if (any && !script) buf_str(b, "\r\n");
}

void cookies_get(Buf *b, const char *url) { Url u; if (url_split(&u, url) == 0) cookie_header(b, &u, 1); }
void cookies_set(const char *url, const char *line)
{
    Url u;
    for (const char *p = line; *p; ++p) if (*p == '\r' || *p == '\n') return;
    if (url_split(&u, url) == 0) cookie_set(&u, line, 1);
}

int same_origin(const char *a, const char *b)
{
    Url x, y;
    return url_split(&x, a) == 0 && url_split(&y, b) == 0 && !strcmp(x.scheme, y.scheme) && !strcmp(x.host, y.host) && x.port == y.port;
}

/* --- Connections --- */
typedef struct { int id; int port, tls; char host[256]; uint64_t used; } Conn;
static Conn g_pool[POOL];
static int g_pool_ready;

static void pool_init(void)
{
    if (!g_pool_ready) for (int i = 0; i < POOL; ++i) g_pool[i].id = -1;
    g_pool_ready = 1;
}

static void conn_close(Conn *c) { if (c->id >= 0) sys_stream_close(c->id); c->id = -1; }

void net_close_idle(void)
{
    pool_init();
    for (int i = 0; i < POOL; ++i)
        if (g_pool[i].id >= 0 && sys_uptime() - g_pool[i].used > 20000) conn_close(&g_pool[i]);
}

static Conn *conn_get(const Url *u, int fresh, int *reused, int *err)
{
    int tls = !strcmp(u->scheme, "https");
    Conn *best = &g_pool[0];
    pool_init();
    for (int i = 0; i < POOL; ++i) {
        Conn *c = &g_pool[i];
        if (c->id >= 0 && c->port == u->port && c->tls == tls && !strcmp(c->host, u->host)) {
            if (!fresh && sys_uptime() - c->used < 20000) { *reused = 1; return c; }
            conn_close(c);
        }
        if (c->id < 0) { if (best->id >= 0) best = c; }
        else if (best->id >= 0 && c->used < best->used) best = c;
    }
    conn_close(best);
    int id = sys_stream_open(u->host, u->port, tls);
    if (id < 0) { *err = id; return 0; }
    best->id = id;
    best->port = u->port;
    best->tls = tls;
    strcpy(best->host, u->host);
    best->used = sys_uptime();
    return best;
}

typedef struct { Conn *c; char *buf; int pos, n; int got; int err; } In;

/* 1: data available, 0: end of stream, < 0: error or cancelled */
static int in_fill(In *in)
{
    uint64_t t0 = sys_uptime();
    if (in->pos < in->n) return 1;
    for (;;) {
        int r = sys_stream_recv(in->c->id, in->buf, 16384, 60);
        if (g_net_pump && g_net_pump()) return in->err = ERR_CANCEL;
        if (r > 0) { in->pos = 0; in->n = r; in->got = 1; return 1; }
        if (r == 0) return 0;
        if (r != -2) return in->err = -9;
        if (sys_uptime() - t0 > IDLE_MS) return in->err = -11;
    }
}

static int in_line(In *in, char *out, int cap)
{
    int n = 0;
    for (;;) {
        int r = in_fill(in);
        if (r <= 0) return -1;
        char c = in->buf[in->pos++];
        if (c == '\n') break;
        if (n + 1 < cap) out[n++] = c;
    }
    while (n > 0 && out[n - 1] == '\r') --n;
    out[n] = '\0';
    return n;
}

static int in_body(In *in, Buf *b, size_t want) /* want = SIZE_MAX: until the stream ends */
{
    while (want > 0) {
        int r = in_fill(in);
        if (r < 0) return -1;
        if (r == 0) return want == (size_t)-1 ? 0 : -1;
        size_t k = (size_t)(in->n - in->pos);
        if (k > want) k = want;
        if (b->len + k > MAX_BODY) { in->err = -12; return -1; }
        buf_add(b, in->buf + in->pos, k);
        in->pos += (int)k;
        if (want != (size_t)-1) want -= k;
    }
    return 0;
}

/* --- One request/response --- */
static int http_once(Resp *r, const Url *u, const Req *rq, const char *origin, char *location, int fresh, int *reused)
{
    int allowed = 0; /* another origin permits scripts to read the answer */
    static char inbuf[16384];
    static char line[8192];
    int err = -5;
    Conn *c = conn_get(u, fresh, reused, &err);
    if (!c) return err;

    Buf q = {0};
    buf_str(&q, rq->method);
    buf_ch(&q, ' ');
    if (u->path[0] != '/') buf_ch(&q, '/');
    for (const char *p = u->path; *p && *p != '#'; ++p) buf_ch(&q, *p);
    buf_str(&q, " HTTP/1.1\r\nHost: ");
    buf_str(&q, u->host);
    if (u->port != (c->tls ? 443 : 80)) { char t[16]; snprintf(t, sizeof(t), ":%d", u->port); buf_str(&q, t); }
    buf_str(&q, "\r\nUser-Agent: Mozilla/5.0 (X11; MariniOS x86_64) MariniWeb/1.0\r\n"
                "Accept: text/html,application/xhtml+xml,text/css,image/webp,image/svg+xml,image/png,image/jpeg,image/gif;q=0.9,*/*;q=0.5\r\n"
                "Accept-Language: de,en;q=0.7\r\nAccept-Encoding: gzip, br\r\nConnection: keep-alive\r\n");
    if (origin) { buf_str(&q, "Origin: "); buf_str(&q, origin); buf_str(&q, "\r\n"); }
    else cookie_header(&q, u, 0);
    if (rq->headers) buf_str(&q, rq->headers);
    if (rq->body || !strcmp(rq->method, "POST")) {
        char t[64];
        snprintf(t, sizeof(t), "Content-Length: %d\r\n", (int)(rq->body ? rq->body_len : 0));
        buf_str(&q, t);
    }
    buf_str(&q, "\r\n");
    if (rq->body) buf_add(&q, rq->body, rq->body_len);
    size_t off = 0;
    while (off < q.len) {
        size_t k = q.len - off > 16384 ? 16384 : q.len - off;
        int s = sys_stream_send(c->id, q.p + off, k);
        if (s <= 0) break;
        off += (size_t)s;
    }
    int sent = off == q.len;
    buf_free(&q);
    if (!sent) { conn_close(c); return -8; }

    In in = { c, inbuf, 0, 0, 0, 0 };
    long clen = -1;
    int chunked = 0, gz = 0, keep, status;
    do {
        if (in_line(&in, line, sizeof(line)) < 0) { conn_close(c); return in.err ? in.err : in.got ? -9 : -8; }
        if (!istarts(line, "HTTP/1.") || strlen(line) < 12) { conn_close(c); return -13; }
        status = atoi(line + 9);
        keep = line[7] == '1';
        location[0] = '\0';
        for (int count = 0; ; ++count) {
            int n = in_line(&in, line, sizeof(line));
            if (n < 0 || count > 300) { conn_close(c); return in.err ? in.err : -9; }
            if (n == 0) break;
            char *v = strchr(line, ':');
            if (!v) continue;
            *v++ = '\0';
            while (is_ws(*v)) ++v;
            if (rq->script && r->head.len < 65536 && !istarts(line, "set-cookie")) { buf_str(&r->head, line); buf_str(&r->head, ": "); buf_str(&r->head, v); buf_ch(&r->head, '\n'); }
            if (ieq(line, "content-disposition")) {
                const char *f = istr(v, "filename=");
                r->attach = istarts(v, "attachment");
                if (f) {
                    size_t k = 0;
                    f += 9;
                    int qu = *f == '"';
                    f += qu;
                    while (*f && (qu ? *f != '"' : *f != ';') && k + 1 < sizeof(r->name)) r->name[k++] = *f++;
                    r->name[k] = '\0';
                }
            }
            else if (ieq(line, "access-control-allow-origin")) allowed = !strcmp(v, "*") || (origin && !strcmp(v, origin));
            else if (ieq(line, "content-length")) clen = is_digit(*v) ? (long)strtoll_simple(v, 0, 10) : -1;
            else if (ieq(line, "transfer-encoding")) chunked = istr(v, "chunked") != 0;
            else if (ieq(line, "content-encoding")) gz = istr(v, "gzip") ? 1 : ieq(v, "br") ? 2 : 0;
            else if (ieq(line, "connection")) { if (istr(v, "close")) keep = 0; }
            else if (ieq(line, "location")) snprintf(location, URL_MAX, "%s", v);
            else if (ieq(line, "set-cookie")) { if (!origin) cookie_set(u, v, 0); }
            else if (ieq(line, "content-type")) {
                snprintf(r->ctype, sizeof(r->ctype), "%s", v);
                const char *cs = istr(v, "charset=");
                if (cs) {
                    int k = 0;
                    cs += 8;
                    if (*cs == '"') ++cs;
                    while (k < 31 && (is_alnum(cs[k]) || cs[k] == '-' || cs[k] == '_')) { r->charset[k] = cs[k]; ++k; }
                    r->charset[k] = '\0';
                }
            }
        }
    } while (status >= 100 && status < 200);

    Buf b = {0};
    int bad = 0;
    if (status == 204 || status == 304 || !strcmp(rq->method, "HEAD")) {
        /* no body */
    } else if (chunked) {
        for (;;) {
            if (in_line(&in, line, sizeof(line)) < 0) { bad = 1; break; }
            char *e = 0;
            long n = (long)strtoll_simple(line, &e, 16);
            if (e == line || n < 0 || n > (long)MAX_BODY) { bad = 1; break; }
            if (n == 0) { while (in_line(&in, line, sizeof(line)) > 0) {} break; }
            if (in_body(&in, &b, (size_t)n) != 0) { bad = 1; break; }
            (void)in_line(&in, line, sizeof(line));
        }
    } else if (clen >= 0) {
        bad = in_body(&in, &b, (size_t)clen) != 0;
    } else {
        keep = 0;
        bad = in_body(&in, &b, (size_t)-1) != 0;
    }
    if (bad || !keep || in.pos < in.n) conn_close(c); else c->used = sys_uptime();
    if (bad && (in.err == ERR_CANCEL || in.err == -12 || b.len == 0 || gz)) {
        buf_free(&b);
        return in.err ? in.err : -9;
    }
    if (gz && b.len) {
        size_t n = 0;
        char *z = gz == 2 ? unbrotli(b.p, b.len, &n) : gunzip(b.p, b.len, &n);
        buf_free(&b);
        if (!z) return -14;
        b.p = z;
        b.len = n;
    }
    if (origin && rq->script && !allowed) { buf_free(&b); return -16; }
    if (!b.p) buf_add(&b, "", 0);
    r->body = b.p;
    r->len = b.len;
    return status;
}

static void explain(Resp *r, int code)
{
    const char *m = 0;
    switch (code) {
        case -2:  m = "Der Server wurde nicht gefunden. Stimmt die Adresse?"; break;
        case -5:  m = "Der Server antwortet nicht."; break;
        case -7:  m = "Zu viele offene Verbindungen."; break;
        case -8: case -9: m = "Die Verbindung wurde unterbrochen."; break;
        case -10: m = "Die Seite leitet zu oft weiter."; break;
        case -11: m = "Der Server hat zu lange nicht geantwortet."; break;
        case -12: m = "Die Datei ist zu gro\xC3\x9F (mehr als 30 MB)."; break;
        case -13: m = "Der Server hat keine g\xC3\xBCltige HTTP-Antwort geschickt."; break;
        case -14: m = "Die komprimierte Antwort ist besch\xC3\xA4" "digt."; break;
        case -15: m = "Diese Adresse kann der Browser nicht \xC3\xB6" "ffnen."; break;
        case -16: m = "Der andere Server erlaubt diesen Zugriff nicht (CORS)."; break;
        case -21: m = "Die Seite wollte auf eine unverschl\xC3\xBCsselte Adresse weiterleiten. Das wurde blockiert."; break;
        case ERR_CANCEL: m = "Abgebrochen."; break;
        default: break;
    }
    if (m) { snprintf(r->err, sizeof(r->err), "%s", m); return; }
    /* Certificate problems come as "reason [issuer: name]" */
    static const struct { const char *en, *de; } T[] = {
        { "clock not set", "Die Uhr des Rechners ist nicht gestellt" },
        { "unknown certificate authority", "Der Aussteller des Zertifikats ist nicht bekannt" },
        { "different host", "Das Zertifikat geh\xC3\xB6rt zu einer anderen Adresse" },
        { "expired", "Das Zertifikat ist abgelaufen (oder die Uhr des Rechners geht falsch)" },
        { "not yet valid", "Das Zertifikat gilt noch nicht (geht die Uhr des Rechners richtig?)" } };
    char t[256] = "";
    (void)sys_net_strerror(code, t, sizeof(t));
    char *who = strstr(t, " [issuer: ");
    if (who) {
        *who = '\0';
        who += 10;
        size_t n = strlen(who);
        if (n && who[n - 1] == ']') who[n - 1] = '\0';
    }
    m = t[0] ? t : "unbekannter Fehler";
    for (int i = 0; i < 5; ++i) if (istr(t, T[i].en)) m = T[i].de;
    snprintf(r->err, sizeof(r->err), "Sichere Verbindung fehlgeschlagen: %s.%s%s", m, who ? " Ausgestellt von: " : "", who ? who : "");
}

static int fetch_file(Resp *r, const char *url)
{
    char path[512];
    size_t n = 0;
    for (const char *p = url + 7; *p && *p != '?' && *p != '#' && n + 1 < sizeof(path); ++p) {
        int hi, lo;
        if (*p == '%' && p[1] && p[2]) {
            hi = lc(p[1]); lo = lc(p[2]);
            path[n++] = (char)(((is_digit(hi) ? hi - '0' : hi - 'a' + 10) << 4) | (is_digit(lo) ? lo - '0' : lo - 'a' + 10));
            p += 2;
        } else path[n++] = *p;
    }
    path[n] = '\0';
    int fd = sys_open(path, O_RDONLY);
    if (fd < 0) { snprintf(r->err, sizeof(r->err), "Datei nicht gefunden: %s", path); return -1; }
    Buf b = {0};
    char tmp[4096];
    int64_t k;
    while ((k = sys_read(fd, tmp, sizeof(tmp))) > 0 && b.len < MAX_BODY) buf_add(&b, tmp, (size_t)k);
    sys_close(fd);
    if (!b.p) buf_add(&b, "", 0);
    r->body = b.p;
    r->len = b.len;
    const char *e = strrchr(path, '.');
    strcpy(r->ctype, e && (ieq(e, ".html") || ieq(e, ".htm")) ? "text/html" : e && ieq(e, ".css") ? "text/css"
           : e && (ieq(e, ".png") || ieq(e, ".jpg") || ieq(e, ".jpeg") || ieq(e, ".gif") || ieq(e, ".bmp") || ieq(e, ".svg") || ieq(e, ".webp")) ? "image/x" : "text/plain");
    return 200;
}

static int fetch_data(Resp *r, const char *url)
{
    const char *p = url + 5, *comma = strchr(p, ',');
    if (!comma) { strcpy(r->err, "Ung\xC3\xBCltige Daten-URL"); return -1; }
    int b64 = 0;
    for (const char *q = p; q < comma; ++q) if (istarts(q, ";base64")) b64 = 1;
    size_t tl = 0;
    while (p + tl < comma && p[tl] != ';' && tl < sizeof(r->ctype) - 1) { r->ctype[tl] = p[tl]; ++tl; }
    Buf b = {0};
    uint32_t acc = 0;
    int bits = 0;
    for (p = comma + 1; *p; ++p) {
        int c = (uint8_t)*p;
        if (c == '%' && p[1] && p[2]) {
            int hi = lc(p[1]), lo = lc(p[2]);
            c = ((is_digit(hi) ? hi - '0' : hi - 'a' + 10) << 4) | (is_digit(lo) ? lo - '0' : lo - 'a' + 10);
            p += 2;
        }
        if (!b64) { buf_ch(&b, (char)c); continue; }
        int v = (c >= 'A' && c <= 'Z') ? c - 'A' : (c >= 'a' && c <= 'z') ? c - 'a' + 26 : is_digit(c) ? c - '0' + 52
              : (c == '+' || c == '-') ? 62 : (c == '/' || c == '_') ? 63 : -1;
        if (v < 0) continue;
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) { bits -= 8; buf_ch(&b, (char)(acc >> bits)); }
    }
    if (!b.p) buf_add(&b, "", 0);
    r->body = b.p;
    r->len = b.len;
    return 200;
}

/* from_url: page that asked for it, NULL for typed addresses and bookmarks */
int web_fetch(Resp *r, const char *url, const char *post, const char *from_url)
{
    Req q = { post ? "POST" : "GET", post, post ? strlen(post) : 0, post ? "Content-Type: application/x-www-form-urlencoded\r\n" : 0, 0, 0 };
    return web_request(r, url, &q, from_url);
}

int web_request(Resp *r, const char *url, const Req *rq, const char *from_url)
{
    Req q = *rq;
    char origin[320] = "null";
    Url fu;
    if (q.script && from_url && url_split(&fu, from_url) == 0) {
        snprintf(origin, sizeof(origin), "%s://%s", fu.scheme, fu.host);
        if (fu.port != (fu.scheme[4] ? 443 : 80)) snprintf(origin + strlen(origin), 16, ":%d", fu.port);
    }
    memset(r, 0, sizeof(*r));
    snprintf(r->url, sizeof(r->url), "%s", url);
    if (istarts(url, "data:")) return r->status = fetch_data(r, url);
    if (istarts(url, "file://")) {
        if (q.script || (from_url && istarts(from_url, "http"))) { /* web pages must not read local files */
            strcpy(r->err, "Webseiten d\xC3\xBCrfen keine lokalen Dateien \xC3\xB6" "ffnen.");
            return r->status = -15;
        }
        return r->status = fetch_file(r, url);
    }
    static char loc[URL_MAX];
    int code = -10;
    for (int hop = 0; hop < MAX_HOPS; ++hop) {
        Url u;
        int reused = 0;
        if (url_split(&u, r->url) != 0) { code = -15; break; }
        const char *org = q.script && !(from_url && same_origin(from_url, r->url)) ? origin : 0;
        if (org && !q.simple) { code = -16; break; }
        r->head.len = 0;
        code = http_once(r, &u, &q, org, loc, 0, &reused);
        if (code == -8 && reused) code = http_once(r, &u, &q, org, loc, 1, &reused); /* stale keep-alive connection */
        if (code < 0) break;
        if (!loc[0] || !(code == 301 || code == 302 || code == 303 || code == 307 || code == 308)) {
            return r->status = code;
        }
        char next[URL_MAX];
        if (url_resolve(next, r->url, loc) != 0 || !istarts(next, "http")) { code = -15; break; }
        if (url_is_secure(r->url) && !url_is_secure(next)) { code = -21; break; }
        if (code == 303 || (code <= 302 && !strcmp(q.method, "POST"))) { q.method = "GET"; q.body = 0; q.headers = 0; }
        const char *frag = strchr(r->url, '#');
        if (frag && !strchr(next, '#') && strlen(next) + strlen(frag) < URL_MAX) strcpy(next + strlen(next), frag);
        strcpy(r->url, next);
        free(r->body);
        r->body = 0;
        r->len = 0;
        r->ctype[0] = r->charset[0] = r->name[0] = '\0';
        r->attach = 0;
        code = -10;
    }
    free(r->body);
    r->body = 0;
    r->len = 0;
    explain(r, code);
    return r->status = code;
}

void resp_free(Resp *r)
{
    free(r->body);
    r->body = 0;
    r->len = 0;
    buf_free(&r->head);
}
