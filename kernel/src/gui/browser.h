/*
 * Enhanced Web Browser Component for AI-OS
 * 
 * Features:
 * - 32 KiB page buffer (4x larger)
 * - Up to 48 clickable links
 * - Better HTML parsing (more tags)
 * - Improved text wrapping
 * - Support for tables, divs, spans
 * - Better color handling
 * - Form-ready structure
 */

#pragma once

#include <stdint.h>

typedef struct {
    int32_t x, y, w, h;
    char    href[256];
    int     is_active;
} BrowserLink;

typedef struct {
    char    src[256];
    int32_t x, y, w, h;
    int     loaded;
} BrowserImg;

typedef struct {
    char   *raw_html;
    int     len;
    
    char    url[256];
    int     scroll_y;
    
    BrowserLink links[48];
    int         link_count;
    
    BrowserImg  images[16];
    int         image_count;
    
    char    status_msg[96];
    int     is_loading;
} BrowserState;

/* Parser states */
typedef enum {
    PARSE_TEXT,
    PARSE_TAG,
    PARSE_SKIP_ELEMENT,
} ParseState;

/* Text style flags */
#define TEXT_BOLD   1
#define TEXT_ITALIC 2
#define TEXT_LINK   4

/* Initialize browser state */
BrowserState* browser_new(void);
void browser_free(BrowserState *b);

/* Load URL (file:// or http://) */
void browser_load_url(BrowserState *b, const char *url);

/* Render to framebuffer */
void browser_render(BrowserState *b, int32_t x, int32_t y, int32_t w, int32_t h);

/* Handle mouse click on links */
int browser_click(BrowserState *b, int32_t mx, int32_t my);

/* Handle scroll */
void browser_scroll(BrowserState *b, int delta);