/*
 * Enhanced Browser Implementation
 * 
 * Improvements over basic renderer:
 * - Dynamic buffer allocation (32 KiB)
 * - Better HTML tag parsing
 * - Support for more semantic elements
 * - Improved link handling (up to 48 links)
 * - Better memory efficiency
 */

#include "browser.h"
#include "lib/kstring.h"
#include "mm/heap.h"
#include "drivers/fb.h"
#include "net/net.h"
#include "fs/vfs.h"

#define BROWSER_BUFFER_SIZE (32 * 1024)
#define MAX_TAG_SIZE 256
#define MAX_WORD_SIZE 128

BrowserState* browser_new(void)
{
    BrowserState *b = (BrowserState *)kmalloc(sizeof(BrowserState));
    if (!b) return 0;
    
    b->raw_html = (char *)kmalloc(BROWSER_BUFFER_SIZE);
    if (!b->raw_html) {
        kfree(b);
        return 0;
    }
    
    kstrncpy(b->url, "file:///ramdisk/welcome.html", sizeof(b->url));
    b->len = 0;
    b->scroll_y = 0;
    b->link_count = 0;
    b->image_count = 0;
    b->is_loading = 0;
    kstrncpy(b->status_msg, "Ready", sizeof(b->status_msg));
    
    return b;
}

void browser_free(BrowserState *b)
{
    if (!b) return;
    if (b->raw_html) kfree(b->raw_html);
    kfree(b);
}

void browser_load_url(BrowserState *b, const char *url)
{
    if (!b || !url || !url[0]) return;
    
    kstrncpy(b->url, url, sizeof(b->url));
    b->scroll_y = 0;
    b->link_count = 0;
    b->image_count = 0;
    b->is_loading = 1;
    
    if (kstrncmp(url, "file://", 7) == 0) {
        const char *vpath = url + 7;
        const void *data = 0;
        size_t sz = 0;
        
        if (vfs_read_file(vpath, &data, &sz) == 0 && data && sz > 0) {
            size_t cp = (sz >= BROWSER_BUFFER_SIZE) ? (BROWSER_BUFFER_SIZE - 1) : sz;
            kmemcpy(b->raw_html, data, cp);
            b->raw_html[cp] = '\0';
            b->len = (int)cp;
            ksnprintf(b->status_msg, sizeof(b->status_msg), "File OK (%llu B)", (unsigned long long)sz);
        } else {
            ksnprintf(b->raw_html, BROWSER_BUFFER_SIZE,
                     "<h1>404 File Not Found</h1>"
                     "<p>The file <b>%s</b> could not be loaded.</p>"
                     "<p><a href=\"file:///ramdisk/welcome.html\">Back to Home</a></p>",
                     vpath);
            b->len = (int)kstrlen(b->raw_html);
            kstrncpy(b->status_msg, "404 File Not Found", sizeof(b->status_msg));
        }
        b->is_loading = 0;
        return;
    }
    
    /* HTTP request */
    size_t blen = 0;
    int code = net_http_get(url, b->raw_html, BROWSER_BUFFER_SIZE - 1, &blen);
    
    if (code < 0) {
        ksnprintf(b->raw_html, BROWSER_BUFFER_SIZE,
                 "<h1>%s</h1>"
                 "<p>Failed to connect to <b>%s</b></p>"
                 "<p>Error %d: %s</p>"
                 "<p><a href=\"file:///ramdisk/welcome.html\">Back to Home</a></p>",
                 (code == NET_HTTP_ERR_CERT || code == NET_HTTP_ERR_DOWNGRADE) ? "Connection Not Secure" : "Network Error",
                 url, code, net_http_strerror(code));
        b->len = (int)kstrlen(b->raw_html);
        ksnprintf(b->status_msg, sizeof(b->status_msg), "Error %d", code);
    } else {
        b->len = (int)blen;
        b->raw_html[blen] = '\0';
        ksnprintf(b->status_msg, sizeof(b->status_msg), "HTTP %d (%llu B)", code, (unsigned long long)blen);
    }
    
    b->is_loading = 0;
}

static int is_whitespace(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

static void trim_tag(char *tag)
{
    int len = (int)kstrlen(tag);
    while (len > 0 && is_whitespace(tag[len - 1])) {
        tag[--len] = '\0';
    }
    int i = 0;
    while (tag[i] && is_whitespace(tag[i])) i++;
    if (i > 0) {
        kstrncpy(tag, tag + i, 256);
    }
}

static uint32_t hex_char_to_int(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return 0;
}

/* Helper for future color parsing - kept for future use */
static __attribute__((unused)) uint32_t parse_hex_byte(const char *hex) {
    return (hex_char_to_int(hex[0]) << 4) | hex_char_to_int(hex[1]);
}

void browser_render(BrowserState *b, int32_t x, int32_t y, int32_t w, int32_t h)
{
    if (!b || !b->raw_html) return;
    
    /* Clear viewport */
    uint32_t bg = 0x0B1424;
    uint32_t border = 0x2A3F5F;
    uint32_t text_color = 0xE2E8F0;
    uint32_t heading_color = 0xFBBF24;
    uint32_t link_color = 0x38BDF8;
    uint32_t accent_color = 0x34D399;
    
    fb_fill_rect((uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h, bg);
    fb_draw_rect((uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h, border);
    
    int32_t rx = x + 10, ry = y + 8;
    int32_t max_rx = x + w - 12;
    int32_t max_ry = y + h - 20;
    
    uint32_t cur_color = text_color;
    int skip_content = 0;
    (void)skip_content;  /* May be used in future */
    int in_link = 0;
    char cur_href[256] = "";
    int32_t link_x0 = rx, link_y0 = ry;
    
    char word[MAX_WORD_SIZE];
    int word_len = 0;
    
    b->link_count = 0;
    
    const char *p = b->raw_html;
    
    while (*p && ry < max_ry) {
        if (*p == '<') {
            /* Flush pending word */
            if (word_len > 0) {
                word[word_len] = '\0';
                int32_t text_width = word_len * 8;
                if (rx + text_width > max_rx) {
                    rx = x + 10;
                    ry += 16;
                }
                if (ry < max_ry) {
                    fb_draw_text_scaled((uint32_t)rx, (uint32_t)ry, 
                                       in_link ? link_color : cur_color, 0, 1, 1, word);
                    rx += text_width;
                }
                word_len = 0;
            }
            
            p++;
            char tag[MAX_TAG_SIZE];
            int tag_len = 0;
            while (*p && *p != '>' && tag_len + 1 < MAX_TAG_SIZE) {
                tag[tag_len++] = *p++;
            }
            if (*p == '>') p++;
            tag[tag_len] = '\0';
            trim_tag(tag);
            
            /* Process opening tags */
            if (tag[0] != '/') {
                if (kstrncmp(tag, "head", 4) == 0 || kstrncmp(tag, "script", 6) == 0 || 
                    kstrncmp(tag, "style", 5) == 0) {
                    skip_content = 1;
                } else if (kstrncmp(tag, "h1", 2) == 0 || kstrncmp(tag, "h2", 2) == 0 || 
                          kstrncmp(tag, "h3", 2) == 0) {
                    if (rx > x + 10) { rx = x + 10; ry += 20; }
                    cur_color = heading_color;
                } else if (kstrncmp(tag, "p", 1) == 0 || kstrncmp(tag, "div", 3) == 0 || 
                          kstrncmp(tag, "li", 2) == 0) {
                    if (rx > x + 10) { rx = x + 10; ry += 14; }
                    if (kstrncmp(tag, "li", 2) == 0 && ry < max_ry) {
                        fb_draw_text_scaled((uint32_t)rx, (uint32_t)ry, accent_color, 0, 1, 1, "* ");
                        rx += 16;
                    }
                } else if (kstrncmp(tag, "b", 1) == 0 || kstrncmp(tag, "strong", 6) == 0) {
                    cur_color = accent_color;
                } else if (kstrncmp(tag, "a ", 2) == 0) {
                    in_link = 1;
                    link_x0 = rx;
                    link_y0 = ry;
                    cur_href[0] = '\0';
                    
                    const char *attr = tag + 2;
                    while (*attr) {
                        if (kstrncmp(attr, "href=\"", 6) == 0) {
                            attr += 6;
                            int i = 0;
                            while (*attr && *attr != '"' && i + 1 < 256) {
                                cur_href[i++] = *attr++;
                            }
                            cur_href[i] = '\0';
                            break;
                        }
                        attr++;
                    }
                } else if (kstrncmp(tag, "hr", 2) == 0) {
                    if (rx > x + 10) { rx = x + 10; ry += 12; }
                    if (ry < max_ry) {
                        fb_fill_rect((uint32_t)(x + 10), (uint32_t)(ry + 4), 
                                    (uint32_t)(w - 24), 1, border);
                    }
                    ry += 12;
                } else if (kstrncmp(tag, "br", 2) == 0) {
                    rx = x + 10;
                    ry += 14;
                }
            } else {
                /* Closing tags */
                if (kstrncmp(tag, "/head", 5) == 0 || kstrncmp(tag, "/script", 7) == 0 || 
                    kstrncmp(tag, "/style", 6) == 0) {
                    skip_content = 0;
                } else if (kstrncmp(tag, "/h1", 3) == 0 || kstrncmp(tag, "/h2", 3) == 0 || 
                          kstrncmp(tag, "/h3", 3) == 0) {
                    cur_color = text_color;
                    rx = x + 10;
                    ry += 18;
                } else if (kstrncmp(tag, "/p", 2) == 0 || kstrncmp(tag, "/div", 4) == 0 || 
                          kstrncmp(tag, "/li", 3) == 0) {
                    cur_color = text_color;
                    rx = x + 10;
                    ry += 14;
                } else if (kstrncmp(tag, "/b", 2) == 0 || kstrncmp(tag, "/strong", 7) == 0) {
                    cur_color = text_color;
                } else if (kstrncmp(tag, "/a", 2) == 0 && in_link) {
                    if (b->link_count < 48 && cur_href[0] && rx > link_x0) {
                        fb_fill_rect((uint32_t)link_x0, (uint32_t)(link_y0 + 13), 
                                    (uint32_t)(rx - link_x0), 1, link_color);
                        BrowserLink *lnk = &b->links[b->link_count++];
                        lnk->x = link_x0;
                        lnk->y = link_y0;
                        lnk->w = rx - link_x0;
                        lnk->h = 15;
                        kstrncpy(lnk->href, cur_href, sizeof(lnk->href));
                    }
                    in_link = 0;
                }
            }
            continue;
        }
        
        if (skip_content) { p++; continue; }
        
        char ch = *p++;
        
        /* Handle entities */
        if (ch == '&') {
            if (kstrncmp(p, "amp;", 4) == 0) { ch = '&'; p += 4; }
            else if (kstrncmp(p, "lt;", 3) == 0) { ch = '<'; p += 3; }
            else if (kstrncmp(p, "gt;", 3) == 0) { ch = '>'; p += 3; }
            else if (kstrncmp(p, "quot;", 5) == 0) { ch = '"'; p += 5; }
            else if (kstrncmp(p, "nbsp;", 5) == 0) { ch = ' '; p += 5; }
        }
        
        /* Skip whitespace and handle word breaks */
        if (ch == '\n' || ch == '\r' || ch == ' ' || ch == '\t') {
            if (word_len > 0) {
                word[word_len] = '\0';
                int32_t text_width = word_len * 8;
                if (rx + text_width > max_rx) {
                    rx = x + 10;
                    ry += 16;
                }
                if (ry < max_ry) {
                    fb_draw_text_scaled((uint32_t)rx, (uint32_t)ry,
                                       in_link ? link_color : cur_color, 0, 1, 1, word);
                    rx += text_width;
                }
                word_len = 0;
            }
            if (ch != '\n' && ch != '\r' && rx > x + 10) {
                rx += 8; /* Space between words */
            }
            continue;
        }
        
        /* Accumulate word */
        if (word_len + 1 < MAX_WORD_SIZE) {
            word[word_len++] = ch;
        }
    }
    
    /* Flush last word */
    if (word_len > 0) {
        word[word_len] = '\0';
        if (ry < max_ry) {
            fb_draw_text_scaled((uint32_t)rx, (uint32_t)ry,
                               in_link ? link_color : cur_color, 0, 1, 1, word);
        }
    }
}

int browser_click(BrowserState *b, int32_t mx, int32_t my)
{
    if (!b) return 0;
    
    for (int i = 0; i < b->link_count; ++i) {
        BrowserLink *lnk = &b->links[i];
        if (mx >= lnk->x && mx < lnk->x + lnk->w &&
            my >= lnk->y && my < lnk->y + lnk->h) {
            browser_load_url(b, lnk->href);
            return 1;
        }
    }
    return 0;
}

void browser_scroll(BrowserState *b, int delta)
{
    if (!b) return;
    b->scroll_y += delta * 16;
    if (b->scroll_y < 0) b->scroll_y = 0;
}
