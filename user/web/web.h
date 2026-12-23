#ifndef MARINI_WEB_H
#define MARINI_WEB_H

#include "libc.h"

/* =========================================================================
 * MariniWeb - a small web browser running entirely in Ring 3.
 *   util.c   arena, strings, UTF-8        font.c    glyph rasterising
 *   net.c    URLs, HTTP/1.1, cookies      image.c   JPEG/PNG/GIF
 *   html.c   tokenizer and tree builder   layout.c  boxes, lines, tables, flex, grid
 *   css.c    parser, selectors, cascade   paint.c   drawing and hit testing
 *   svg.c    vector pictures              js.c      JavaScript (QuickJS) and the DOM
 *   main.c   tabs, toolbar, forms, history, bookmarks
 * ========================================================================= */

#define URL_MAX   2048
#define DEPTH_MAX 200           /* deeper elements become siblings */

/* --- util.c --- */
typedef struct ArBlock { struct ArBlock *next; size_t used, cap; } ArBlock;
typedef struct { ArBlock *head; size_t total; } Arena;

void *ar_alloc(Arena *a, size_t n);                  /* zeroed, never fails (exits on OOM) */
char *ar_strn(Arena *a, const char *s, size_t n);
char *ar_str(Arena *a, const char *s);
void  ar_free(Arena *a);
void *xmalloc(size_t n);

typedef struct { char *p; size_t len, cap; } Buf;    /* growing byte buffer, always NUL-terminated */
void buf_add(Buf *b, const void *s, size_t n);
void buf_str(Buf *b, const char *s);
void buf_ch(Buf *b, char c);
void buf_utf8(Buf *b, uint32_t cp);
void buf_free(Buf *b);

int      lc(int c);
int      is_ws(int c);
int      is_digit(int c);
int      is_alnum(int c);
int      ieq(const char *a, const char *b);
int      ieqn(const char *a, const char *b, size_t n);
int      istarts(const char *s, const char *prefix);
const char *istr(const char *hay, const char *needle);
uint32_t hash_n(const char *s, size_t n);
uint32_t hash_lc(const char *s, size_t n);
uint32_t utf8_next(const char **p, const char *end);
double   num_parse(const char **p);                  /* CSS number; *p unchanged if none */
float    fmin2(float a, float b);
float    fmax2(float a, float b);
void     sort_ptrs(void **v, int n, int (*cmp)(const void *, const void *)); /* stable */

/* --- net.c --- */
typedef struct {
    int    status;                                   /* HTTP status, 200 for local, < 0 error */
    char  *body;                                     /* malloc'ed, NUL-terminated */
    size_t len;
    char   ctype[96];
    char   charset[32];
    char   url[URL_MAX];                             /* after redirects */
    char   err[320];
    char   name[128];                                /* file name suggested by the server */
    int    attach;                                   /* server wants it to be saved */
    Buf    head;                                     /* response header lines, only for script requests */
} Resp;

/* Requests of scripts. Another origin gets no cookies and has to allow the access (CORS) */
typedef struct {
    const char *method, *body;                       /* body may be NULL */
    size_t      body_len;
    const char *headers;                             /* extra lines, each with CR LF */
    int         simple;                              /* no preflight needed: may go to other origins */
    int         script;                              /* CORS rules apply */
} Req;

int  url_resolve(char out[URL_MAX], const char *base, const char *ref); /* 0 = ok */
void url_host(const char *url, char *out, size_t cap);
int  url_is_secure(const char *url);
void url_encode(Buf *b, const char *s);              /* application/x-www-form-urlencoded */
int  web_fetch(Resp *r, const char *url, const char *post_body, const char *from_url);
int  web_request(Resp *r, const char *url, const Req *q, const char *from_url);
int  same_origin(const char *a, const char *b);
void url_display(char *out, size_t cap, const char *url); /* xn-- names with German letters readable */
void cookies_get(Buf *b, const char *url);           /* for scripts: without HttpOnly */
void cookies_set(const char *url, const char *line);
void resp_free(Resp *r);
void net_close_idle(void);
extern int (*g_net_pump)(void);                      /* called while waiting; nonzero cancels */

/* --- html.c --- */
#define TAGS(X) \
    X(html) X(head) X(body) X(title) X(meta) X(link) X(style) X(script) X(base) X(noscript) X(template) \
    X(div) X(span) X(p) X(a) X(img) X(br) X(hr) X(h1) X(h2) X(h3) X(h4) X(h5) X(h6) X(ul) X(ol) X(li) \
    X(dl) X(dt) X(dd) X(table) X(thead) X(tbody) X(tfoot) X(tr) X(td) X(th) X(caption) X(colgroup) X(col) \
    X(form) X(input) X(button) X(select) X(option) X(optgroup) X(textarea) X(label) X(fieldset) X(legend) \
    X(pre) X(code) X(b) X(i) X(strong) X(em) X(u) X(s) X(small) X(big) X(sub) X(sup) X(font) X(center) \
    X(blockquote) X(address) X(article) X(aside) X(details) X(summary) X(dialog) X(figure) X(figcaption) \
    X(footer) X(header) X(main) X(menu) X(nav) X(section) X(search) X(svg) X(math) X(iframe) X(video) X(audio) \
    X(object) X(embed) X(canvas) X(picture) X(source) X(track) X(area) X(map) X(param) X(wbr) X(frame) \
    X(frameset) X(noframes) X(xmp) X(textpath) X(hgroup) X(dir) X(marquee)
enum { T_NONE = 0,
#define X(t) T_##t,
TAGS(X)
#undef X
T_COUNT };

typedef struct Attr { struct Attr *next; const char *name, *value; } Attr;
typedef struct Style Style;
typedef struct Image Image;

typedef struct Node {
    struct Node *parent, *first, *last, *next, *prev;
    uint8_t      is_text, tag, in_svg;
    uint8_t      checked;           /* form state */
    uint8_t      kind;              /* 0 element or text, 2 fragment, 3 comment (empty text node) */
    uint8_t      started;           /* script: ran already or must never run */
    uint32_t     js;                /* 1 + index of its script object, 0 = none */
    uint16_t     n_cls;
    const char  *name;              /* lower case element name */
    const char  *text;              /* text nodes: NUL-terminated */
    uint32_t     text_len;
    uint32_t     name_h, id_h;
    uint32_t    *cls_h;
    Attr        *attrs;
    Style       *style, *before, *after;
    Image       *img;
    char        *value;             /* malloc'ed text of input/textarea */
    struct Node *picked;            /* select: chosen option */
    uint32_t   *canvas_px;
    uint32_t    canvas_w, canvas_h;
} Node;

typedef struct {
    Arena  *a;
    Node   *root, *head, *body;
    char    base[URL_MAX];
} Doc;

void        html_parse(Doc *d, Arena *a, const char *s, size_t n);
Node       *html_fragment(Arena *a, const char *s, size_t n, int svg); /* returns a node that holds the parsed children */
Node       *node_new(Arena *a, const char *name, int svg);
Node       *text_new(Arena *a, const char *s, size_t n);
void        node_insert(Node *parent, Node *n, Node *before);          /* before = NULL: at the end */
void        node_unlink(Node *n);
void        attr_set(Arena *a, Node *n, const char *name, const char *value); /* value = NULL: remove */
void        html_serialize(Buf *b, const Node *n, int self);
const char *attr(const Node *n, const char *name);   /* NULL if missing */
Node       *node_next(const Node *n, const Node *root); /* document order */
char       *to_utf8(const char *s, size_t n, const char *charset, size_t *out_n);

/* --- css.c --- */
typedef enum { L_AUTO = 0, L_LEN, L_NONE, L_MIN, L_MAX, L_FIT } LenKind;
typedef struct { float px, pct; uint8_t kind; } Len; /* L_LEN: px + pct * base (pct 1.0 = 100 %) */

typedef enum { D_NONE, D_BLOCK, D_INLINE, D_INLINE_BLOCK, D_LIST_ITEM, D_TABLE, D_INLINE_TABLE, D_ROW_GROUP,
               D_ROW, D_CELL, D_CAPTION, D_COLUMN, D_FLEX, D_INLINE_FLEX, D_GRID, D_CONTENTS } Display;
enum { POS_STATIC, POS_RELATIVE, POS_ABSOLUTE, POS_FIXED };
enum { FL_NONE, FL_LEFT, FL_RIGHT, FL_BOTH };
enum { WS_NORMAL, WS_NOWRAP, WS_PRE, WS_PRE_WRAP, WS_PRE_LINE };
enum { TA_LEFT, TA_RIGHT, TA_CENTER, TA_JUSTIFY };
enum { VA_BASELINE, VA_TOP, VA_MIDDLE, VA_BOTTOM, VA_SUB, VA_SUPER, VA_LENGTH };
enum { AL_AUTO, AL_START, AL_END, AL_CENTER, AL_STRETCH, AL_BETWEEN, AL_AROUND, AL_EVENLY };
enum { DECO_UNDER = 1, DECO_THROUGH = 2, DECO_OVER = 4 };
enum { TR_NONE, TR_UPPER, TR_LOWER, TR_CAPITAL };
enum { OV_VISIBLE, OV_HIDDEN, OV_SCROLL };
enum { LS_NONE, LS_DISC, LS_CIRCLE, LS_SQUARE, LS_DECIMAL, LS_LALPHA, LS_UALPHA, LS_LROMAN, LS_UROMAN };

#define GRID_TRACKS 16
typedef struct { uint8_t kind; float min_px, v, pct; } Track; /* kind: 0 px/pct, 1 fr, 2 auto/min/max-content */
typedef struct { uint8_t n; Track t[GRID_TRACKS]; float repeat_min; } Tracks;
typedef struct { uint8_t rows, cols; uint32_t cell[12][GRID_TRACKS]; } Areas;

typedef struct Var { struct Var *next; uint32_t h; const char *value; } Var;

/* Painting properties of SVG shapes; copied on the first change */
enum { PAINT_NONE, PAINT_COLOR, PAINT_CURRENT, PAINT_URL };
typedef struct { uint8_t kind; uint32_t color; const char *id; } Paint;
typedef struct {
    Paint    fill, stroke, stop;
    float    stroke_w, stroke_w_pct, fill_op, stroke_op, stop_op, miter, dash[8], dash_off;
    uint8_t  evenodd, clip_evenodd, cap, join, n_dash, anchor; /* cap: butt round square; join: miter round bevel */
    const char *clip;                    /* id of a <clipPath> */
} SvgStyle;

typedef struct { uint32_t c; float px, pct; uint8_t has_pos; } Stop;
typedef struct Grad {
    struct Grad *next;
    uint8_t  kind, repeat, n, over;      /* kind: 0 linear, 1 radial, 2 conic; over: in front of the picture */
    uint8_t  corner;                     /* linear: 0 use angle, else "to" bits: 1 top 2 right 4 bottom 8 left */
    uint8_t  circle, extent;             /* radial: 0 farthest-corner 1 closest-side 2 farthest-side 3 explicit */
    float    angle;                      /* radians, 0 = up, clockwise */
    Len      cx, cy, rx, ry;
    Stop     st[12];
} Grad;
typedef struct Shadow { struct Shadow *next; float x, y, blur, spread; uint32_t c; uint8_t inset; } Shadow;

struct Style {
    /* inherited */
    uint32_t color;
    float    font_px, line_h;            /* line_h: < 0 factor, else px */
    uint8_t  bold, italic, family;       /* family: 0 sans, 1 serif, 2 mono */
    uint8_t  align, ws, transform, list_style, hidden, wrap_any, collapse;
    float    indent, letter, spacing_x, spacing_y;
    const Var *vars;
    const SvgStyle *svg;
    const Shadow *text_shadow;
    uint16_t weight, face;               /* face: web font, 0 = built-in */
    /* reset per element */
    uint8_t  display, position, sticky, flt, clear, deco, valign, overflow, border_box;
    float    valign_px;
    uint32_t bg;                         /* ARGB, 0 = transparent */
    const char *bg_url;
    uint8_t  bg_repeat, bg_size;         /* repeat: 3 both, 1 x, 2 y, 0 none; size: 0 auto, 1 cover, 2 contain, 3 bg_w/bg_h */
    Len      bg_x, bg_y;
    Image   *bg_img;
    Len      bg_w, bg_h;
    const Grad *grads;
    const char *mask_url;                /* picture whose alpha cuts out the background */
    Image   *mask_img;
    const Shadow *shadow;
    Len      tx, ty;                     /* transform: translate() */
    Len      w, h, min_w, min_h, max_w, max_h;
    Len      m[4], p[4], inset[4];       /* top right bottom left */
    float    bw[4];
    uint32_t bc[4];
    uint8_t  bs[4];                      /* 0 none, 1 solid, 2 dashed, 3 dotted */
    float    radius;
    float    opacity;
    int      z;
    uint8_t  has_z;
    uint8_t  fdir, fwrap, justify, items, self, content_al, justify_items, justify_self; /* fdir: 1 column, 2 reversed */
    float    grow, shrink, gap_x, gap_y;
    Len      basis;
    int      order;
    const Tracks *cols, *rows;
    const Areas  *areas;
    uint32_t area;                       /* hash of grid-area name */
    int16_t  col_a, col_b, row_a, row_b; /* grid lines, 0 = auto, negative = from the end */
    uint8_t  col_span, row_span;
    float    aspect;
    const char *content;                 /* ::before/::after text */
};

typedef struct Sheet Sheet;
Sheet *css_new(Arena *a, float vw, float vh, float zoom, int svg_only); /* vw/vh: device pixels */
void   css_arena(Sheet *s, Arena *styles);           /* computed styles go there */
void   css_add(Sheet *s, const char *text, size_t n, const char *base_url, int origin); /* origin 0 UA, 1 author */
void   css_style_tree(Sheet *s, Doc *d);
int    css_matches(Sheet *s, const Node *n, const char *sel); /* -1: invalid selector */
int    css_media(Sheet *s, const char *query);
int    css_supports(const char *cond);
int    css_color(const char *v, uint32_t cur, uint32_t *out);
typedef struct FontFace { struct FontFace *next; uint32_t name_h; uint16_t w0, w1; uint8_t italic, state; /* 0 not needed, 1 needed, 2 ready, 3 failed */ int id, slot; const char *url, *ranges; } FontFace;
FontFace *css_faces(Sheet *s);
extern int g_js_on;                                  /* media feature "scripting", <noscript> */
extern const char *(*g_css_import)(const char *url, size_t *len);
Style *css_anon(Arena *a, const Style *parent, int display);

/* --- font.c --- */
typedef struct { int w, h, xoff, yoff; const uint8_t *px; } Glyph;
typedef void (*OutlineFn)(void *arg, int kind, const float *xy);
int          font_init(void);
void         font_changed(void);                     /* a web font arrived */
void         font_use(FontFace *faces);              /* web fonts of the page that is laid out or drawn next */
int          font_load(FontFace *f, const uint8_t *data, size_t n);
void         font_drop(FontFace *faces);             /* frees all fonts of a list */
int          font_face_for(const Style *st, FontFace *faces, FontFace **out, int cap); /* faces a style can use, best first */
uint8_t     *font_unpack(const uint8_t *d, size_t n, size_t *out_n);                 /* woff.c */
char        *unbrotli(const char *s, size_t n, size_t *out_n);
uint8_t     *outline_mask(void (*emit)(void *ctx, OutlineFn add, void *arg), void *ctx, int *x, int *y, int *w, int *h); /* svg.c */
float        font_width(const Style *st, const char *s, int n);
void         font_metrics(const Style *st, float *asc, float *desc);
/* Calls add(arg, points, xy) for each piece: 0 = move (1 point), 1 line, 2 quadratic, 3 cubic curve; y grows downwards */
void         font_outline(const Style *st, uint32_t cp, void (*add)(void *, int, const float *), void *arg, float *adv);
const Glyph *font_glyph(const Style *st, uint32_t cp, float frac, float *adv);

/* --- image.c --- */
struct Image {
    Image      *next;
    const char *url;
    int         state;                   /* 0 waiting, 1 ready, 2 failed */
    int         w, h;                    /* natural size */
    int         pw, ph;                  /* stored pixels (may be reduced) */
    uint32_t   *px;                      /* ARGB */
    int         sw, sh;                  /* cached scaled copy */
    uint32_t   *spx;
    Node       *svg;                     /* vector picture: drawn at the size that is needed */
    struct SvgDoc *own;                  /* its document, if it is not part of the page */
};
int             img_decode(Image *im, const void *data, size_t n);
uint32_t       *img_shrink(const uint32_t *src, int sw, int sh, int dw, int dh);
const uint32_t *img_scaled(Image *im, int w, int h);
void            img_free(Image *im);

/* --- svg.c --- */
int       svg_load(Image *im, const char *data, size_t n);           /* stand-alone file */
void      svg_inline(Image *im, Node *svg);                          /* <svg> in a page */
uint32_t *svg_render(Image *im, int w, int h);                       /* malloc'ed ARGB */
void      svg_free(Image *im);
extern float g_zoom;                                                 /* device pixels per CSS pixel */

/* --- layout.c --- */
typedef enum { B_BLOCK, B_INLINE, B_TEXT, B_REPLACED, B_BREAK } BoxKind;

typedef struct Frag {
    struct Frag *next;
    float        x, y, w, h;             /* relative to the block's border box */
    float        base;                   /* baseline (text) */
    const char  *t;
    int          len;
    uint8_t      deco_box, edge_l, edge_r;
    struct Box  *box;                    /* text, inline box or atomic box */
} Frag;

typedef struct Box {
    struct Box  *parent, *first, *last, *next;
    Node        *node;
    const Style *st;
    uint8_t      kind, inl_ctx, laid, vis_clip;
    float        x, y, w, h;             /* border box, relative to the parent's border box */
    float        m[4], p[4];             /* used margins and padding */
    float        cmt, cmb;               /* collapsed margins */
    float        min_w, max_w;           /* intrinsic outer sizes, < 0 unknown */
    float        key_w, key_fw, key_fh, key_ch;
    float        vy0, vy1;               /* vertical extent including overflow */
    const char  *text;
    int          len;
    Frag        *frags, *last_frag;
    void        *items;
    int          n_items;
    const char  *marker;
    int          col, colspan, rowspan;
    float        shift, nat_h, mark_base;/* vertical-align shift of cells, height before stretching, first baseline */
    uint8_t      atom;                   /* inline-level box laid out as a block */
} Box;

typedef struct { Arena *a; Doc *doc; float vw, vh; } LayoutCtx;
Box *layout_page(LayoutCtx *c);
int  is_control(const Node *n);

/* --- js.c --- */
typedef struct Js Js;
Js  *js_open(void *page, Doc *d, const char *url);
void js_close(Js *j);
int  js_run(Js *j, const char *src, size_t n, const char *name, int module, Node *script);
int  js_event(Js *j, Node *target, const char *type, const char *init); /* init: JSON-like object text or NULL; 1 = default prevented */
int  js_wants(Js *j, const char *type);
int  js_poll(Js *j);                                 /* timers, promises, one finished request; 1 = did something */
int  js_code_attr(Js *j, const char *code);          /* javascript: links */
extern char g_js_note[160];                          /* last error message, for the status bar */
/* provided by main.c; coordinates in CSS pixels */
void host_dirty(void *page, int what);               /* 0 content, 1 style sheets, 2 script file added */
void host_layout(void *page);
int  host_rect(void *page, const Node *n, float r[4]);
void host_view(void *page, float r[5]);              /* width, height, scroll y, page height, scroll x */
void host_scroll(void *page, float y);
void host_navigate(void *page, const char *url, int how); /* 0 new entry, 1 replace, 2 reload, 3 new tab */
void host_history(void *page, int delta);
void host_push(void *page, const char *url, int replace);
int  host_history_length(void *page);
void host_title(void *page, const char *t);
void host_focus(void *page, Node *n);
Node *host_focused(void *page);
void host_submit(void *page, Node *form, Node *by);
void host_message(void *page, const char *text);
const char *host_value(Node *n);
void host_set_value(void *page, Node *n, const char *v);
Sheet *host_sheet(void *page);
int  host_user_gesture(void);

/* --- paint.c --- */
typedef struct { uint32_t *px; int stride; int x0, y0, x1, y1; } Canvas; /* pixels plus clip rectangle */
void cv_fill(const Canvas *c, float x, float y, float w, float h, uint32_t argb);
void cv_round(const Canvas *c, float x, float y, float w, float h, float r, uint32_t argb);
float cv_text(const Canvas *c, const Style *st, float x, float base, const char *s, int n, uint32_t argb);
void cv_image(const Canvas *c, Image *im, float x, float y, float w, float h, float opacity);
extern int g_hide_overlays;              /* leave out large fixed boxes (dialogs, cookie walls) */
void paint_page(const Canvas *c, Box *root, float ox, float oy, Node *focus, int caret, float vw, float vh);
Node *hit_test(Box *root, float x, float y, float scroll);
Box  *find_box(Box *root, const Node *n, float *x, float *y);

#endif
