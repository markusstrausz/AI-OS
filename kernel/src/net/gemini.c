#include "net/gemini.h"
#include "net/net.h"
#include "lib/kstring.h"

/* Default points to QEMU host bridge (10.0.2.2:11434) running tools/gemini_bridge.py */
static char g_endpoint[160] = "http://10.0.2.2:11434/gemini";
static char g_api_key[128]  = "";

void        gemini_set_endpoint(const char *url) { if (url && url[0]) kstrncpy(g_endpoint, url, sizeof(g_endpoint)); }
const char *gemini_get_endpoint(void)            { return g_endpoint; }
void        gemini_set_api_key(const char *key)  { if (key) kstrncpy(g_api_key, key, sizeof(g_api_key)); }
const char *gemini_get_api_key(void)             { return g_api_key; }

static size_t append_json_escaped(char *dst, size_t cap, size_t pos, const char *src)
{
    if (!src) return pos;
    for (; *src; ++src) {
        char c = *src;
        const char *esc = 0;
        if (c == '"')       esc = "\\\"";
        else if (c == '\\') esc = "\\\\";
        else if (c == '\n') esc = "\\n";
        else if (c == '\r') esc = "\\r";
        else if (c == '\t') esc = "\\t";

        if (esc) {
            while (*esc && pos + 1 < cap) dst[pos++] = *esc++;
        } else if ((unsigned char)c >= 32) {
            if (pos + 1 < cap) dst[pos++] = c;
        }
    }
    return pos;
}

static void extract_json_text_field(const char *json, char *out, size_t cap)
{
    /* Search for "text" key (used by both Gemini REST API and bridge response) */
    const char *p = json;
    while (*p) {
        if (kstrncmp(p, "\"text\"", 6) == 0) {
            const char *q = p + 6;
            while (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n') q++;
            if (*q == ':') {
                q++;
                while (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n') q++;
                if (*q == '"') {
                    q++;
                    size_t n = 0;
                    while (*q && *q != '"' && n + 1 < cap) {
                        if (*q == '\\' && q[1]) {
                            q++;
                            if (*q == 'n')      out[n++] = '\n';
                            else if (*q == 'r') out[n++] = '\r';
                            else if (*q == 't') out[n++] = '\t';
                            else                out[n++] = *q;
                            q++;
                        } else {
                            out[n++] = *q++;
                        }
                    }
                    out[n] = '\0';
                    return;
                }
            }
        }
        p++;
    }
    kstrncpy(out, json, cap);
}

int gemini_ask(const char *prompt, const char *code_ctx_opt, char *reply_out, size_t reply_cap)
{
    if (!prompt || !reply_out || reply_cap < 16)
        return -1;
    if (!net_is_ready()) {
        kstrncpy(reply_out, "No active network card (e1000/rtl8139).", reply_cap);
        return -1;
    }

    static char payload[4096];
    size_t pos = 0;
    const char *prefix;
    if (g_api_key[0] != '\0') {
        prefix = "{\"api_key\":\"";
        while (*prefix && pos + 1 < sizeof(payload)) payload[pos++] = *prefix++;
        pos = append_json_escaped(payload, sizeof(payload), pos, g_api_key);
        prefix = "\",\"contents\":[{\"parts\":[{\"text\":\"";
    } else {
        prefix = "{\"contents\":[{\"parts\":[{\"text\":\"";
    }
    while (*prefix && pos + 1 < sizeof(payload)) payload[pos++] = *prefix++;
    pos = append_json_escaped(payload, sizeof(payload), pos, prompt);

    if (code_ctx_opt && code_ctx_opt[0]) {
        const char *ctx_hdr = "\\n\\nCurrent C-IDE code:\\n";
        while (*ctx_hdr && pos + 1 < sizeof(payload)) payload[pos++] = *ctx_hdr++;
        pos = append_json_escaped(payload, sizeof(payload), pos, code_ctx_opt);
    }

    const char *suffix = "\"}]}]}";
    while (*suffix && pos + 1 < sizeof(payload)) payload[pos++] = *suffix++;
    payload[pos] = '\0';

    static char resp[8192];
    size_t rlen = 0;
    char direct_url[320];
    const char *target = g_endpoint;
    if (g_api_key[0] != '\0' && kstrcmp(g_endpoint, "http://10.0.2.2:11434/gemini") == 0) {
        ksnprintf(direct_url, sizeof(direct_url),
                  "https://generativelanguage.googleapis.com/v1beta/models/gemini-2.5-flash:generateContent?key=%s",
                  g_api_key);
        target = direct_url;
    }
    int code = net_http_post(target, "application/json", payload, pos, resp, sizeof(resp), &rlen);
    if (code < 0) {
        ksnprintf(reply_out, reply_cap,
                  "Connection error (%d: %s) to %s.\nStart host bridge: python tools/gemini_bridge.py",
                  code, net_http_strerror(code), target == g_endpoint ? g_endpoint : "googleapis.com");
        return code;
    }

    extract_json_text_field(resp, reply_out, reply_cap);
    return code;
}
