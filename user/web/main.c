#include "web.h"

#define TABS_H   30
#define BAR_H    40
#define STATUS_H 20
#define SCROLL_W 12
#define MAX_TABS 8
#define MAX_HIST 60
#define MAX_IMGS 250
#define MAX_CSS  40
#define INPUT_MAX 2000

typedef struct { const Node *n; int off; } Mark2; /* a place in the text */

typedef struct {
    Arena    dom, css, sty, lay;       /* document, style sheets, computed styles, boxes */
    Doc      doc;
    Sheet   *sheet;
    struct File *files;                /* style sheets that were fetched */
    Box     *root;
    Image   *imgs, *svgs;              /* files; pictures drawn from inline <svg> */
    int      n_imgs, css_left, fonts_left, failed; /* failed: error page, never call it secure */
    char     url[URL_MAX];
    char     title[128];
    float    scroll, zoom;
    int      vw, vh;                 /* viewport the page was laid out for */
    Node    *focus;
    int      caret, edited;
    /* JavaScript */
    Js      *js;
    Node    *over;                     /* element under the pointer */
    int      building, dirty, css_dirty, scripts_done, js_kills;
    /* text of the current layout, for searching and selecting */
    struct Piece *pieces;
    int      n_pieces, cap_pieces;
    Mark2    sel_a, sel_b;             /* selection, in the order of clicking */
    /* file that can be saved */
    char    *dl;
    size_t   dl_n;
    char     dl_name[128];
} Page;

typedef struct File { struct File *next; const char *url, *text; size_t n; } File;
typedef struct Piece { const Frag *f; const Box *block; const Node *n; float x, y; int off; } Piece;

typedef struct {
    Page *page;
    char *hist[MAX_HIST];
    float pos[MAX_HIST];
    int   n, cur;                    /* cur: index of the shown entry, -1 none */
} Tab;

static void restyle(Page *p);
static void build_sheet(Page *p);
static int script_event(Page *p, Node *n, const char *type, const char *init);
static void show_html(Page *p, const char *html);
static void find_run(int keep);

typedef enum { NAV_NONE, NAV_OPEN, NAV_STEP, NAV_RELOAD } NavKind;

static UWindow g_win;
static uint32_t *g_px;               /* drawn off screen, then copied: no flicker */
static int W, H;                     /* window */
static int VW, VH;                   /* page viewport */
static int g_lay_w, g_lay_h;         /* the same, once the user has stopped pulling at the window */
static uint64_t g_resize_ms = 0;
static Tab g_tabs[MAX_TABS];
static int g_ntabs, g_tab;
static int g_busy;                   /* somebody up the stack uses a page: do not free any */
static int g_close_tab = -1;         /* closed as soon as nobody does */
static int g_gesture;                /* a click or key is being handled */
static int g_nav_replace, g_nav_save;
static char g_hover[URL_MAX];        /* target of the link under the pointer */
static int g_running = 1, g_dirty = 1, g_loading, g_cancel, g_relayout;
static uint64_t g_last_draw;
static char g_status[256];

static NavKind g_nav;                /* requested by the event handler, done by the main loop */
static int  g_nav_step, g_nav_tab;
static char g_nav_url[URL_MAX];
static char *g_nav_post;

static char g_bar[URL_MAX];
static int  g_bar_focus, g_bar_caret, g_bar_all;

static struct { int open, caret, n, cur, cap; char *text; struct { int p0, c0, p1, c1; } *hit; } g_find;
static struct { int down, moved, x, y, bar; uint64_t t; } g_ptr; /* pressed button */

static struct { Node *node; Node *opt[200]; int n, first, x, y, w, rows; } g_pop;

static char g_marks_path[64];
typedef struct { char *url, *title; } Mark;
static Mark g_marks[100];
static int g_nmarks;

static Style UI, UIB;

static void show_url(void);
static Tab *tab(void) { return &g_tabs[g_tab]; }
static Page *page(void) { return g_tabs[g_tab].page; }

/* ===================== Bookmarks ===================== */

static void marks_load(void)
{
    /* /disk survives a reboot, /home only lives in RAM */
    snprintf(g_marks_path, sizeof(g_marks_path), "%s/lesezeichen.txt", sys_disk_ready() ? "/disk" : "/home");
    int fd = sys_open(g_marks_path, O_RDONLY);
    if (fd < 0) return;
    Buf b = {0};
    char t[1024];
    int64_t n;
    while ((n = sys_read(fd, t, sizeof(t))) > 0 && b.len < 200000) buf_add(&b, t, (size_t)n);
    sys_close(fd);
    for (char *p = b.p; p && *p && g_nmarks < 100; ) {
        char *e = strchr(p, '\n'), *tabc = strchr(p, '\t');
        if (e) *e = '\0';
        if (tabc && (!e || tabc < e)) {
            *tabc = '\0';
            if (istarts(p, "http") || istarts(p, "file:")) { g_marks[g_nmarks].url = strdup(p); g_marks[g_nmarks++].title = strdup(tabc + 1); }
        }
        if (!e) break;
        p = e + 1;
    }
    buf_free(&b);
}

static int marks_save(void)
{
    Buf b = {0};
    for (int i = 0; i < g_nmarks; ++i) { buf_str(&b, g_marks[i].url); buf_ch(&b, '\t'); buf_str(&b, g_marks[i].title); buf_ch(&b, '\n'); }
    int fd = sys_open(g_marks_path, O_WRONLY | O_CREAT | O_TRUNC);
    int ok = fd >= 0;
    if (ok && b.len) ok = sys_write(fd, b.p, b.len) == (int64_t)b.len;
    if (fd >= 0 && sys_close(fd) != 0) ok = 0; /* written to the disk here */
    buf_free(&b);
    return ok;
}

static int mark_find(const char *url) { for (int i = 0; i < g_nmarks; ++i) if (!strcmp(g_marks[i].url, url)) return i; return -1; }

static void mark_toggle(void)
{
    Page *p = page();
    if (!p || istarts(p->url, "about:")) return;
    int i = mark_find(p->url);
    if (i >= 0) {
        free(g_marks[i].url);
        free(g_marks[i].title);
        for (; i + 1 < g_nmarks; ++i) g_marks[i] = g_marks[i + 1];
        --g_nmarks;
        strcpy(g_status, "Lesezeichen entfernt");
    } else if (g_nmarks < 100) {
        char t[128];
        snprintf(t, sizeof(t), "%s", p->title[0] ? p->title : p->url);
        for (char *c = t; *c; ++c) if (*c == '\t' || *c == '\n') *c = ' ';
        g_marks[g_nmarks].url = strdup(p->url);
        g_marks[g_nmarks++].title = strdup(t);
        strcpy(g_status, "Lesezeichen gespeichert");
    }
    if (!marks_save()) strcpy(g_status, "Lesezeichen konnten nicht gespeichert werden");
    g_dirty = 1;
}

/* ===================== Built-in pages ===================== */

static void html_text(Buf *b, const char *s)
{
    for (; *s; ++s) {
        if (*s == '<') buf_str(b, "&lt;");
        else if (*s == '>') buf_str(b, "&gt;");
        else if (*s == '&') buf_str(b, "&amp;");
        else if (*s == '"') buf_str(b, "&quot;");
        else buf_ch(b, *s);
    }
}

static const char PAGE_CSS[] =
    "<style>body{font-family:sans-serif;margin:0;background:#f4f6fa;color:#1b2333}main{max-width:720px;margin:40px auto;padding:0 20px}"
    "h1{font-size:30px;margin:0 0 6px}.s{color:#5a657a;margin:0 0 24px}form{display:flex;gap:8px;margin:0 0 12px}"
    "input[name]{flex:1;font-size:16px;padding:9px 12px;border:1px solid #b9c2d3;border-radius:6px}"
    "button{background:#2456c4;color:#fff;border:0;border-radius:6px;padding:9px 18px;font-size:15px}"
    "h2{font-size:17px;margin:28px 0 10px}.g{display:grid;grid-template-columns:repeat(3,1fr);gap:10px}"
    ".g a{display:block;background:#fff;border:1px solid #dde3ee;border-radius:8px;padding:12px;text-decoration:none;color:#2456c4;overflow:hidden}"
    ".g small{display:block;color:#5a657a;margin-top:3px;white-space:nowrap;overflow:hidden}"
    ".e{background:#fff;border:1px solid #dde3ee;border-left:4px solid #c43d24;border-radius:8px;padding:18px 22px}code{word-break:break-all}</style>";

static char *start_page(void)
{
    Buf b = {0};
    buf_str(&b, "<!doctype html><meta charset=utf-8><title>Startseite</title>");
    buf_str(&b, PAGE_CSS);
    buf_str(&b, "<main><h1>MariniWeb</h1><p class=s>Suche oder gib oben eine Adresse ein.</p>"
        "<form action=\"https://html.duckduckgo.com/html/\"><input name=q placeholder=\"Im Web suchen (DuckDuckGo)\"><button>Suchen</button></form>"
        "<form action=\"https://de.wikipedia.org/w/index.php\"><input name=search placeholder=\"In Wikipedia nachschlagen\"><button>Wikipedia</button></form>");
    buf_str(&b, "<h2>Lesezeichen</h2><div class=g>");
    for (int i = 0; i < g_nmarks; ++i) {
        char host[256];
        url_host(g_marks[i].url, host, sizeof(host));
        buf_str(&b, "<a href=\""); html_text(&b, g_marks[i].url); buf_str(&b, "\">");
        html_text(&b, g_marks[i].title); buf_str(&b, "<small>"); html_text(&b, host); buf_str(&b, "</small></a>");
    }
    if (!g_nmarks)
        buf_str(&b, "<a href=\"https://de.wikipedia.org/wiki/Wikipedia:Hauptseite\">Wikipedia<small>de.wikipedia.org</small></a>"
            "<a href=\"https://text.npr.org/\">NPR Nachrichten<small>text.npr.org</small></a>"
            "<a href=\"file:///home/welcome.html\">Willkommen<small>Lokale Datei</small></a>");
    buf_str(&b, "</div><h2>Gut zu wissen</h2><ul><li>Mit dem Stern neben der Adresse merkst du dir eine Seite.</li>"
        "<li>Viele Seiten mit JavaScript funktionieren, gro\xC3\x9F" "e Web-Anwendungen und Videos nicht. Der Knopf JS schaltet Skripte ab.</li>"
        "<li>Tasten: Strg+L Adresse, Strg+N neuer Tab, Strg+W Tab schlie\xC3\x9F" "en, Strg+D Lesezeichen, Bild auf/ab bl\xC3\xA4ttern.</li>"
        "<li>Strg+F sucht in der Seite. Mit der Maus markierter Text l\xC3\xA4sst sich mit Strg+C kopieren. Strg und + oder - \xC3\xA4ndert die Gr\xC3\xB6\xC3\x9F" "e. Strg+S speichert.</li></ul></main>");
    return b.p;
}

static char *error_page(const char *url, const Resp *r)
{
    Buf b = {0};
    buf_str(&b, "<!doctype html><meta charset=utf-8><title>Seite nicht geladen</title>");
    buf_str(&b, PAGE_CSS);
    buf_str(&b, "<main><div class=e><h1>Seite nicht geladen</h1><p>");
    html_text(&b, r->err);
    buf_str(&b, "</p><p><code>"); html_text(&b, url); buf_str(&b, "</code></p>");
    if (r->status == -20) buf_str(&b, "<p>Der Server konnte sich nicht ausweisen. Es wurden keine Daten gesendet.</p>"
        "<p>Steht oben bei \xE2\x80\x9E" "Ausgestellt von\xE2\x80\x9C der Name eines Virenscanners oder einer Firma, dann liest dieses Programm die verschl\xC3\xBCsselten Verbindungen des Rechners mit. "
        "MariniWeb kennt dessen Zertifikat nicht. Schalte dort das Pr\xC3\xBC" "fen von HTTPS-Verbindungen aus.</p>");
    buf_str(&b, "</div></main>");
    return b.p;
}

/* ===================== Loading ===================== */

static int pump(void);

static void page_free(Page *p)
{
    if (!p) return;
    for (Image *i = p->imgs; i; i = i->next) img_free(i);
    for (Image *i = p->svgs; i; i = i->next) img_free(i);
    for (Node *n = p->doc.root; n; n = node_next(n, p->doc.root)) {
        free(n->value);
        n->value = 0;
        free(n->canvas_px);
        n->canvas_px = 0;
    }
    js_close(p->js);
    if (p->sheet) font_drop(css_faces(p->sheet));
    free(p->pieces);
    free(p->dl);
    ar_free(&p->css);
    ar_free(&p->lay);
    ar_free(&p->sty);
    ar_free(&p->dom);
    free(p);
}

static void relayout(Page *p)
{
    font_use(css_faces(p->sheet));
    p->n_pieces = -1;
    ar_free(&p->lay);
    LayoutCtx c = { &p->lay, &p->doc, (float)VW, (float)VH };
    p->root = layout_page(&c);
    g_dirty = 1;
    if (g_find.open && p == page()) find_run(1);
}

static float max_scroll(const Page *p) { return fmax2(p->root->vy1 - (float)VH, 0); }

static void scroll_to(Page *p, float y)
{
    p->scroll = (float)(int)fmin2(fmax2(y, 0), max_scroll(p));
    g_dirty = 1;
}

static Page *g_building;

static char *load_css(const char *url, const char *from, size_t *n)
{
    char u[URL_MAX];
    Resp r;
    Page *p = g_building;
    snprintf(u, sizeof(u), "%s", url);
    if (url_is_secure(from) && istarts(u, "http://")) { /* no unencrypted parts in secure pages */
        if (strlen(url) + 2 > sizeof(u)) return 0;
        snprintf(u, sizeof(u), "https://%s", url + 7);
    }
    for (File *f = p->files; f; f = f->next) if (!strcmp(f->url, u)) { *n = f->n; return (char *)(uintptr_t)f->text; }
    if (p->css_left <= 0 || g_cancel) return 0;
    --p->css_left;
    if (web_fetch(&r, u, 0, from) < 200 || r.status >= 300 || (r.ctype[0] && istr(r.ctype, "html"))) { resp_free(&r); return 0; }
    char *t = to_utf8(r.body, r.len, r.charset[0] ? r.charset : "utf-8", n);
    resp_free(&r);
    File *f = (File *)ar_alloc(&p->dom, sizeof(File));
    f->url = ar_str(&p->dom, u);
    f->text = ar_strn(&p->dom, t ? t : "", t ? *n : 0);
    f->n = t ? *n : 0;
    f->next = p->files;
    p->files = f;
    free(t);
    return (char *)(uintptr_t)f->text;
}

static const char *import_css(const char *url, size_t *n)
{
    return load_css(url, g_building->url, n);
}

static Image *want_image(Page *p, const char *ref)
{
    char u[URL_MAX];
    if (!ref || !*ref) return 0;
    int data = istarts(ref, "data:");
    if (!data) {
        if (url_resolve(u, p->doc.base, ref)) return 0;
        char *h = strchr(u, '#');
        if (h) *h = '\0';
        if (url_is_secure(p->url) && istarts(u, "http://")) { char t[URL_MAX]; snprintf(t, sizeof(t), "https://%s", u + 7); strcpy(u, t); }
    }
    const char *url = data ? ref : u;
    Image **at = &p->imgs;
    for (; *at; at = &(*at)->next) if (!strcmp((*at)->url, url)) return *at;
    if (p->n_imgs >= MAX_IMGS) return 0;
    Image *im = (Image *)ar_alloc(&p->dom, sizeof(Image));
    im->url = ar_str(&p->dom, url);
    *at = im;
    p->n_imgs++;
    return im;
}

/* First candidate of a srcset that is at least 1x / 400 px wide, else the first */
static const char *from_srcset(Arena *a, const char *s)
{
    const char *best = 0;
    size_t bn = 0;
    while (s && *s) {
        while (is_ws(*s) || *s == ',') ++s;
        const char *u = s;
        while (*s && !is_ws(*s)) ++s;
        size_t n = (size_t)(s - u);
        while (n && u[n - 1] == ',') --n;
        while (is_ws(*s)) ++s;
        int v = atoi(s);
        while (*s && *s != ',') ++s;
        if (!best) { best = u; bn = n; }
        if (v == 1 || v >= 400) { best = u; bn = n; break; }
    }
    return best && bn ? ar_strn(a, best, bn) : 0;
}

static void collect_images(Page *p)
{
    for (Node *n = p->doc.root; n; n = node_next(n, p->doc.root)) {
        if (n->is_text || !n->style || n->style->display == D_NONE || n->in_svg) continue;
        if (n->tag == T_img || (n->tag == T_input && attr(n, "type") && ieq(attr(n, "type"), "image"))) {
            const char *src = attr(n, "src"), *lazy = attr(n, "data-src");
            if ((!src || !*src || istarts(src, "data:image/gif") || istarts(src, "data:image/svg")) && lazy) src = lazy;
            if (!src || !*src) src = from_srcset(&p->dom, attr(n, "srcset") ? attr(n, "srcset") : attr(n, "data-srcset"));
            n->img = want_image(p, src);
        }
        if (n->tag == T_svg) {
            if (!n->img) { n->img = (Image *)ar_alloc(&p->dom, sizeof(Image)); n->img->url = ""; n->img->next = p->svgs; p->svgs = n->img; }
            svg_inline(n->img, n);
        }
        Style *st[3] = { n->style, n->before, n->after };
        for (int i = 0; i < 3; ++i) if (st[i] && st[i]->display) {
            if (st[i]->bg_url) st[i]->bg_img = want_image(p, st[i]->bg_url);
            if (st[i]->mask_url) st[i]->mask_img = want_image(p, st[i]->mask_url);
        }
    }
}

/* Does a unicode-range contain letters we are likely to need? */
static int range_ok(const char *r)
{
    if (!r) return 1;
    while (*r) {
        while (*r && lc(*r) != 'u') ++r;
        if (r[0] && r[1] == '+') {
            uint32_t v[2] = { 0, 0 };
            int k = 0;
            for (r += 2; *r && *r != ','; ++r) {
                int c = lc(*r), d = is_digit(c) ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
                if (*r == '-' && !k) { k = 1; v[1] = 0; continue; }
                if (*r == '?') { v[0] = v[0] * 16; v[1] = v[1] * 16 + 15; continue; }
                if (d < 0) continue;
                v[k] = v[k] * 16 + (uint32_t)d;
                if (!k) v[1] = v[0];
            }
            if ((v[0] <= 'e' && v[1] >= 'e') || (v[0] <= 0xE4 && v[1] >= 0xE4) || (v[0] >= 0xE000 && v[0] <= 0xF8FF)) return 1;
        } else if (*r) ++r;
    }
    return 0;
}

/* Marks the web fonts that styles of this page refer to */
static void want_fonts(Page *p)
{
    FontFace *all = css_faces(p->sheet), *f[16];
    if (!all) return;
    uint32_t seen[64];
    int ns = 0;
    for (Node *n = p->doc.root; n; n = node_next(n, p->doc.root)) {
        const Style *st[3] = { n->style, n->before, n->after };
        for (int i = 0; i < 3 && !n->is_text; ++i) {
            if (!st[i] || !st[i]->face || st[i]->display == D_NONE) continue;
            uint32_t key = ((uint32_t)st[i]->face << 16) | ((uint32_t)st[i]->weight << 1) | st[i]->italic;
            int known = 0;
            for (int k = 0; k < ns && !known; ++k) known = seen[k] == key;
            if (known) continue;
            if (ns < 64) seen[ns++] = key;
            int k = font_face_for(st[i], all, f, 16);
            for (int j = 0; j < k; ++j) if (f[j]->state == 0) f[j]->state = range_ok(f[j]->ranges) ? 1 : 3;
        }
    }
}

/* Loads one more web font. Returns 0 when done. */
static int load_font(void)
{
    Page *p = page();
    if (!p) return 0;
    for (FontFace *f = css_faces(p->sheet); f; f = f->next) {
        if (f->state != 1) continue;
        char u[URL_MAX];
        Resp r;
        f->state = 3;
        if (p->fonts_left-- <= 0) return 1;
        const char *url = f->url;
        if (url_is_secure(p->url) && istarts(url, "http://")) { snprintf(u, sizeof(u), "https://%s", url + 7); url = u; }
        strcpy(g_status, "Lade Schriften");
        g_dirty = 1;
        g_cancel = 0;
        ++g_busy;
        int st = web_fetch(&r, url, 0, p->url);
        --g_busy;
        if (st == 200 && r.len && font_load(f, (const uint8_t *)r.body, r.len)) { font_changed(); g_relayout = 1; }
        else if (g_cancel) f->state = 1;
        resp_free(&r);
        g_status[0] = '\0';
        return 1;
    }
    return 0;
}

/* Computes all styles again. Boxes refer to them, so the layout follows at once. */
static void restyle(Page *p)
{
    ar_free(&p->lay);
    ar_free(&p->sty);
    css_arena(p->sheet, &p->sty);
    css_style_tree(p->sheet, &p->doc);
    collect_images(p);
    want_fonts(p);
    p->dirty = 0;
    relayout(p);
}

/* Brings the boxes up to date after changes by scripts or a new zoom level */
static void refresh(Page *p)
{
    if (!p || p->building || !p->root) return;
    if (p->css_dirty || p->zoom != g_zoom || p->vw != g_lay_w || p->vh != g_lay_h) {
        float k = p->zoom > 0 ? g_zoom / p->zoom : 1;
        ++g_busy;
        build_sheet(p);
        --g_busy;
        restyle(p);
        p->scroll = fmin2(p->scroll * k, fmax2(p->root->vy1 - (float)VH, 0));
    } else if (p->dirty) {
        restyle(p);
        p->scroll = fmin2(p->scroll, fmax2(p->root->vy1 - (float)VH, 0));
    }
}

static void node_text(const Node *n, Buf *b)
{
    for (const Node *t = n->first; t; t = node_next(t, n)) if (t->is_text) buf_add(b, t->text, t->text_len);
}

static void squeeze(char *out, size_t cap, const char *s)
{
    size_t n = 0;
    while (is_ws(*s)) ++s;
    for (; *s && n + 1 < cap; ++s) {
        if (is_ws(*s)) { if (n && out[n - 1] != ' ') out[n++] = ' '; }
        else out[n++] = *s;
    }
    while (n && (out[n - 1] == ' ' || (*s && ((uint8_t)out[n - 1] & 0xC0) == 0x80))) --n;
    out[n] = '\0';
}

static void init_forms(Page *p)
{
    for (Node *n = p->doc.root; n; n = node_next(n, p->doc.root)) {
        if (n->tag == T_input && attr(n, "checked")) n->checked = 1;
        if (n->tag == T_select) {
            Node *first = 0;
            n->picked = 0;
            for (Node *o = n->first; o; o = node_next(o, n)) {
                if (o->tag != T_option) continue;
                if (!first) first = o;
                if (attr(o, "selected")) n->picked = o;
            }
            if (!n->picked) n->picked = first;
        }
    }
}

static void set_status(const char *what, const char *url)
{
    char host[256];
    url_host(url, host, sizeof(host));
    snprintf(g_status, sizeof(g_status), "%s %s", what, host);
    g_dirty = 1;
}

/* Reads all style sheets of the page (files come from the cache the second time) */
static void build_sheet(Page *p)
{
    Node *root = p->doc.root;
    Page *outer = g_building; /* a click can get here while another page is loading */
    g_building = p;
    p->building = 1;
    g_css_import = import_css;
    FontFace *old = p->sheet ? css_faces(p->sheet) : 0;
    Arena old_css = p->css;
    p->css = (Arena){ 0, 0 };
    p->zoom = g_zoom;
    p->vw = g_lay_w;
    p->vh = g_lay_h;
    p->css_dirty = 0;
    p->sheet = css_new(&p->css, (float)VW, (float)VH, g_zoom, 0);
    for (Node *x = root; x && !g_cancel; x = node_next(x, root)) {
        if ((x->tag == T_style || x->tag == T_link) && g_js_on && x->parent && x->parent->tag == T_noscript) continue;
        if (x->tag == T_style && !x->in_svg) {
            const char *m = attr(x, "media");
            Buf b = {0};
            if (m && *m) { buf_str(&b, "@media "); buf_str(&b, m); buf_ch(&b, '{'); }
            node_text(x, &b);
            if (m && *m) buf_ch(&b, '}');
            if (b.p) css_add(p->sheet, b.p, b.len, p->doc.base, 1);
            buf_free(&b);
        } else if (x->tag == T_link && attr(x, "rel") && attr(x, "href")) {
            const char *rel = attr(x, "rel"), *m = attr(x, "media");
            char u[URL_MAX];
            if (!istr(rel, "stylesheet") || istr(rel, "alternate") || attr(x, "disabled") || (m && (ieq(m, "print") || ieq(m, "speech")))) continue;
            if (url_resolve(u, p->doc.base, attr(x, "href"))) continue;
            size_t l = 0;
            char *t = load_css(u, p->url, &l);
            if (!t) continue;
            if (m && *m) {
                Buf b = {0};
                buf_str(&b, "@media "); buf_str(&b, m); buf_ch(&b, '{');
                buf_add(&b, t, l);
                buf_ch(&b, '}');
                css_add(p->sheet, b.p, b.len, u, 1);
                buf_free(&b);
            } else css_add(p->sheet, t, l, u, 1);
        }
    }
    g_building = outer;
    p->building = 0;
    /* Web fonts that are loaded already stay usable */
    for (FontFace *f = old; f; f = f->next)
        for (FontFace *k = css_faces(p->sheet); k && f->state >= 2; k = k->next)
            if (k->state == 0 && k->name_h == f->name_h && k->w0 == f->w0 && k->italic == f->italic && !strcmp(k->url, f->url)) { k->state = f->state; k->slot = f->slot; f->state = 0; break; }
    if (old) font_drop(old);
    font_changed();
    ar_free(&old_css);
}

/* Builds a page from html (UTF-8). Returns NULL if cancelled. */
static Page *build_page(const char *html, size_t n, const char *url, char refresh[URL_MAX])
{
    Page *p = (Page *)xmalloc(sizeof(Page));
    memset(p, 0, sizeof(*p));
    snprintf(p->url, sizeof(p->url), "%s", url);
    p->css_left = MAX_CSS;
    p->fonts_left = 24;
    html_parse(&p->doc, &p->dom, html, n);
    snprintf(p->doc.base, sizeof(p->doc.base), "%s", url);
    refresh[0] = '\0';

    Node *root = p->doc.root;
    for (Node *x = root; x; x = node_next(x, root)) {
        if (x->tag == T_base && attr(x, "href")) {
            char u[URL_MAX];
            if (!url_resolve(u, url, attr(x, "href")) && istarts(u, "http")) strcpy(p->doc.base, u);
        } else if (x->tag == T_title && !p->title[0] && !x->in_svg) {
            Buf b = {0};
            node_text(x, &b);
            squeeze(p->title, sizeof(p->title), b.p ? b.p : "");
            buf_free(&b);
        } else if (x->tag == T_meta && attr(x, "http-equiv") && ieq(attr(x, "http-equiv"), "refresh") && attr(x, "content")) {
            const char *c = attr(x, "content"), *u = istr(c, "url=");
            if (u && atoi(c) <= 5) {
                char t[URL_MAX];
                snprintf(t, sizeof(t), "%s", u + 4 + (u[4] == '\'' || u[4] == '"'));
                size_t l = strlen(t);
                if (l && (t[l - 1] == '\'' || t[l - 1] == '"')) t[l - 1] = '\0';
                (void)url_resolve(refresh, url, t);
            }
        }
    }

    build_sheet(p);
    if (g_cancel) { page_free(p); return 0; }
    init_forms(p);
    restyle(p);
    return p;
}

static int scroll_to_id(Page *p, const char *url)
{
    const char *h = strchr(url, '#');
    char id[256];
    size_t n = 0;
    if (!h) return 0;
    for (++h; *h && n + 1 < sizeof(id); ++h) {
        if (*h == '%' && h[1] && h[2]) {
            int a = lc(h[1]), b = lc(h[2]);
            id[n++] = (char)(((is_digit(a) ? a - '0' : a - 'a' + 10) << 4) | (is_digit(b) ? b - '0' : b - 'a' + 10));
            h += 2;
        } else id[n++] = *h;
    }
    id[n] = '\0';
    if (!n || ieq(id, "top")) { scroll_to(p, 0); return 1; }
    for (Node *x = p->doc.root; x; x = node_next(x, p->doc.root)) {
        if (x->is_text) continue;
        const char *i = attr(x, "id"), *nm = x->tag == T_a ? attr(x, "name") : 0;
        if (!((i && !strcmp(i, id)) || (nm && !strcmp(nm, id)))) continue;
        for (Node *q = x; q; q = q->parent) { /* open <details> around it */
            if (q->tag == T_details && !attr(q, "open")) return 0;
        }
        float bx, by;
        Node *t = x;
        while (t && !find_box(p->root, t, &bx, &by)) t = node_next(t, p->doc.root);
        if (t) scroll_to(p, by - 8);
        return 1;
    }
    return 0;
}

/* ===================== Saving files ===================== */

static const char *dl_dir(void)
{
    return sys_disk_ready() ? "/disk/Downloads" : "/home/Downloads";
}

/* A harmless file name from the header or the address */
static void file_name(char *out, size_t cap, const Resp *r)
{
    char t[256];
    const char *s = r->name;
    if (!*s) {
        size_t n = 0, a = 0;
        const char *p = strstr(r->url, "://");
        p = p ? p + 3 : r->url;
        while (p[n] && p[n] != '?' && p[n] != '#') { if (p[n] == '/') a = n + 1; ++n; }
        snprintf(t, sizeof(t), "%.*s", (int)(a ? n - a : 0), p + a);
        s = t;
    }
    const char *slash = strrchr(s, '/'), *back = strrchr(s, '\\');
    if (slash) s = slash + 1;
    if (back && back > s) s = back + 1;
    size_t n = 0;
    while (*s == '.' || *s == ' ') ++s;
    for (; *s && n + 1 < cap && n < 50; ++s) out[n++] = is_alnum(*s) || *s == '.' || *s == '-' || *s == '_' ? *s : '_';
    out[n] = '\0';
    if (!n) snprintf(out, cap, "download%s", istr(r->ctype, "html") ? ".html" : istr(r->ctype, "pdf") ? ".pdf" : ".bin");
}

static void save_download(Page *p)
{
    char path[256];
    const char *dir = dl_dir(), *dot = strrchr(p->dl_name, '.');
    FileStat st;
    if (!p->dl) return;
    if (sys_stat(dir, &st) != 0) (void)sys_mkdir(dir);
    int stem = dot ? (int)(dot - p->dl_name) : (int)strlen(p->dl_name);
    for (int i = 1; i < 100; ++i) { /* never replace a file */
        if (i == 1) snprintf(path, sizeof(path), "%s/%s", dir, p->dl_name);
        else snprintf(path, sizeof(path), "%s/%.*s-%d%s", dir, stem, p->dl_name, i, dot ? dot : "");
        if (sys_stat(path, &st) != 0) break;
    }
    int fd = sys_open(path, O_WRONLY | O_CREAT | O_TRUNC), ok = fd >= 0;
    for (size_t off = 0; ok && off < p->dl_n; ) {
        size_t k = p->dl_n - off > 65536 ? 65536 : p->dl_n - off;
        int64_t w = sys_write(fd, p->dl + off, k);
        if (w <= 0) ok = 0; else off += (size_t)w;
    }
    if (fd >= 0) sys_close(fd);
    if (ok && (sys_stat(path, &st) != 0 || st.size != p->dl_n)) ok = 0;
    if (!ok && fd >= 0) (void)sys_unlink(path);
    Buf b = {0};
    buf_str(&b, "<!doctype html><meta charset=utf-8><title>Download</title>");
    buf_str(&b, PAGE_CSS);
    buf_str(&b, ok ? "<main><h1>Gespeichert</h1><p><code>" : "<main><div class=e><h1>Nicht gespeichert</h1><p>Vielleicht ist kein Platz mehr frei. Ziel: <code>");
    html_text(&b, path);
    buf_str(&b, "</code></p>");
    if (ok && istarts(path, "/home")) buf_str(&b, "<p class=s>Ohne eingebundenes Laufwerk liegt die Datei nur im Arbeitsspeicher und ist nach dem Ausschalten weg.</p>");
    buf_str(&b, "</main>");
    if (ok) { free(p->dl); p->dl = 0; p->dl_n = 0; }
    show_html(p, b.p);
    buf_free(&b);
}

/* Replaces the content of a built-in page */
static void show_html(Page *p, const char *html)
{
    p->focus = 0;
    strcpy(p->title, "Download");
    html_parse(&p->doc, &p->dom, html, strlen(html));
    build_sheet(p);
    restyle(p);
    p->scroll = 0;
}

static void load(int ti, const char *url_in, char *post, NavKind kind, int step)
{
    Tab *t = &g_tabs[ti];
    char url[URL_MAX], refresh[URL_MAX] = "";
    snprintf(url, sizeof(url), "%s", url_in);
    if (t->page && t->cur >= 0) t->pos[t->cur] = t->page->scroll;
    int keep = kind == NAV_RELOAD || kind == NAV_STEP, replace = g_nav_replace;
    g_nav_replace = 0;
    float restore = kind == NAV_STEP ? t->pos[t->cur + step] : kind == NAV_RELOAD && t->page ? t->page->scroll : 0;
    char from[URL_MAX] = "";
    if (t->page) strcpy(from, t->page->url);

    g_cancel = 0;
    g_loading = 1;
    ++g_busy;
    Page *p = 0;
    for (int hop = 0; hop < 4; ++hop) {
        set_status("Verbinde mit", url);
        (void)pump();
        Resp r;
        memset(&r, 0, sizeof(r));
        char *html = 0;
        size_t n = 0, dl_n = 0;
        char *dl = 0, dl_name[128] = "";
        int failed = 0;
        if (istarts(url, "about:")) {
            html = start_page();
            n = strlen(html);
            strcpy(r.url, "about:start");
        } else if (web_fetch(&r, url, post, kind == NAV_OPEN && from[0] ? from : 0) < 0) {
            if (g_cancel) { resp_free(&r); break; }
            html = error_page(url, &r);
            failed = 1;
            n = strlen(html);
        } else {
            const char *ct = r.ctype;
            int save = r.attach || g_nav_save;
            if (save) ct = ct[0] && !istr(ct, "html") ? ct : "application/x-download";
            int is_html = !ct[0] || istr(ct, "html") || istr(ct, "xml");
            if (!ct[0] && r.len) { /* no type sent: look at the data */
                const char *s = r.body;
                while (is_ws(*s)) ++s;
                is_html = *s == '<';
            }
            if (save) is_html = 0;
            if (is_html) html = to_utf8(r.body, r.len, r.charset, &n);
            else {
                Buf b = {0};
                buf_str(&b, "<!doctype html><meta charset=utf-8><title>");
                html_text(&b, strrchr(r.url, '/') ? strrchr(r.url, '/') + 1 : r.url);
                buf_str(&b, "</title>");
                if (!save && istarts(ct, "image/")) {
                    buf_str(&b, "<style>body{background:#222;margin:20px;text-align:center}img{max-width:100%}</style><img src=\"");
                    html_text(&b, r.url);
                    buf_str(&b, "\" alt=\"Bild\">");
                } else if (!save && (istarts(ct, "text/") || istr(ct, "json") || istr(ct, "javascript"))) {
                    size_t l;
                    char *u8 = to_utf8(r.body, r.len, r.charset, &l);
                    buf_str(&b, "<pre style=\"white-space:pre-wrap;word-break:break-word\">");
                    html_text(&b, u8);
                    buf_str(&b, "</pre>");
                    free(u8);
                } else {
                    buf_str(&b, PAGE_CSS);
                    file_name(dl_name, sizeof(dl_name), &r);
                    char sz[32];
                    snprintf(sz, sizeof(sz), r.len < 10240 ? "%d Byte" : r.len < 10240000 ? "%d KB" : "%d MB", (int)(r.len < 10240 ? r.len : r.len < 10240000 ? r.len / 1024 : r.len >> 20));
                    buf_str(&b, "<main><h1>Datei herunterladen</h1><p class=s>");
                    html_text(&b, dl_name);
                    buf_str(&b, " \xC2\xB7 "); buf_str(&b, sz); buf_str(&b, "</p><p>Von: ");
                    char host[256];
                    url_host(r.url, host, sizeof(host));
                    html_text(&b, host);
                    buf_str(&b, "</p><div class=g><a href=\"about:save\">Speichern<small>");
                    html_text(&b, dl_dir());
                    buf_str(&b, "</small></a></div></main>");
                    dl = r.body; /* taken over by the page */
                    dl_n = r.len;
                    r.body = 0;
                }
                html = b.p;
                n = b.len;
            }
        }
        char final[URL_MAX];
        g_nav_save = 0;
        strcpy(final, r.url[0] ? r.url : url);
        resp_free(&r);
        set_status("Lade", final);
        (void)pump();
        p = g_cancel ? 0 : build_page(html, n, final, refresh);
        free(html);
        if (!p) { free(dl); break; }
        p->dl = dl;
        p->dl_n = dl_n;
        strcpy(p->dl_name, dl_name);
        if (failed || dl || istarts(final, "about:")) p->scripts_done = 1; /* built-in pages have no scripts */
        p->failed = failed;
        if (refresh[0] && hop < 3 && strcmp(refresh, final) && !(url_is_secure(final) && !url_is_secure(refresh)) && istarts(refresh, "http")) {
            page_free(p);
            p = 0;
            strcpy(url, refresh);
            post = 0;
            continue;
        }
        break;
    }
    g_loading = 0;
    --g_busy;
    if (!p) { strcpy(g_status, "Abgebrochen"); g_dirty = 1; return; }

    page_free(t->page);
    t->page = p;
    g_pop.node = 0;
    g_find.open = g_find.n = 0;
    g_ptr.down = 0;
    g_hover[0] = '\0';
    if (kind == NAV_STEP) t->cur += step;
    if (!keep) {
        if (replace && t->cur >= 0) { free(t->hist[t->cur]); t->hist[t->cur] = strdup(p->url); t->pos[t->cur] = 0; }
        else if (t->cur < 0 || strcmp(t->hist[t->cur], p->url)) {
            for (int i = t->cur + 1; i < t->n; ++i) free(t->hist[i]);
            t->n = t->cur + 1;
            if (t->n == MAX_HIST) {
                free(t->hist[0]);
                memmove(t->hist, t->hist + 1, (MAX_HIST - 1) * sizeof(char *));
                memmove(t->pos, t->pos + 1, (MAX_HIST - 1) * sizeof(float));
                --t->n;
            }
            t->hist[t->n] = strdup(p->url);
            t->pos[t->n] = 0;
            t->cur = t->n++;
        }
        (void)scroll_to_id(p, p->url);
    } else {
        scroll_to(p, restore);
    }
    if (ti == g_tab && !g_bar_focus) show_url();
    g_status[0] = '\0';
    g_dirty = 1;
}

/* Loads one more picture, those near the visible part first. Returns 0 when done. */
static int load_image(void)
{
    Page *p = page();
    Image *next = 0;
    if (!p) return 0;
    int left = 0;
    for (Image *i = p->imgs; i; i = i->next) if (i->state == 0) { ++left; if (!next) next = i; }
    if (!next) return 0;
    for (Node *n = p->doc.root; n; n = node_next(n, p->doc.root)) {
        float x, y;
        if (!n->img || n->img->state || !find_box(p->root, n, &x, &y)) continue;
        if (y > p->scroll - 300 && y < p->scroll + (float)VH + 300) { next = n->img; break; }
    }
    snprintf(g_status, sizeof(g_status), "Lade Bilder (%d \xC3\xBC" "brig)", left);
    g_dirty = 1;
    Resp r;
    g_cancel = 0;
    next->state = 2;
    ++g_busy;
    int st = web_fetch(&r, next->url, 0, p->url);
    --g_busy;
    if (st == 200 && r.len) (void)img_decode(next, r.body, r.len);
    else if (g_cancel) next->state = 0;
    resp_free(&r);
    if (next->state == 1) g_relayout = 1; /* sizes may have changed */
    if (left <= 1) g_status[0] = '\0';
    return 1;
}

/* ===================== Text: pieces, selection, search ===================== */

static void add_pieces(Page *p, const Box *b, float x, float y)
{
    for (const Frag *f = b->frags; f; f = f->next) {
        if (!f->t || !f->len || f->box->st->hidden || f->box->kind != B_TEXT) {
            if (!f->t && !f->deco_box && f->box->kind == B_BLOCK && f->box->st->position < POS_ABSOLUTE) add_pieces(p, f->box, x + f->box->x, y + f->box->y);
            continue;
        }
        if (p->n_pieces == p->cap_pieces) {
            p->cap_pieces = p->cap_pieces ? p->cap_pieces * 2 : 512;
            p->pieces = (Piece *)realloc(p->pieces, (size_t)p->cap_pieces * sizeof(Piece));
            if (!p->pieces) { p->n_pieces = p->cap_pieces = 0; return; }
        }
        Piece *k = &p->pieces[p->n_pieces];
        *k = (Piece){ f, b, f->box->node, x, y, 0 };
        if (p->n_pieces && k[-1].n == k->n) k->off = k[-1].off + k[-1].f->len;
        p->n_pieces++;
    }
    for (const Box *q = b->first; q; q = q->next) {
        if (q->kind == B_TEXT || q->kind == B_BREAK || q->st->position == POS_FIXED) continue;
        if (b->inl_ctx && q->atom && q->st->position < POS_ABSOLUTE) continue; /* done above */
        add_pieces(p, q, q->kind == B_INLINE ? x : x + q->x, q->kind == B_INLINE ? y : y + q->y);
    }
}

static void need_pieces(Page *p)
{
    if (p->n_pieces >= 0) return;
    p->n_pieces = 0;
    add_pieces(p, p->root, 0, 0);
}

static int piece_of(const Page *p, Mark2 m, int *c)
{
    int last = -1;
    if (!m.n) return -1;
    for (int i = 0; i < p->n_pieces; ++i) {
        const Piece *k = &p->pieces[i];
        if (k->n != m.n) continue;
        last = i;
        if (m.off <= k->off + k->f->len) { *c = m.off - k->off; return i; }
    }
    if (last >= 0) *c = p->pieces[last].f->len;
    return last;
}

static int char_at(const Piece *k, float x) /* offset of the gap between characters next to x */
{
    float w = 0, px = x - k->x - k->f->x;
    int i = 0;
    while (i < k->f->len) {
        const char *s = k->f->t + i;
        utf8_next(&s, k->f->t + k->f->len);
        int n = (int)(s - k->f->t) - i;
        float g = font_width(k->f->box->st, k->f->t + i, n);
        if (px < w + g / 2) break;
        w += g;
        i += n;
    }
    return i;
}

/* Text place closest to a point of the page */
static Mark2 mark_at(Page *p, float x, float y)
{
    float best = 1e18f;
    int bi = -1;
    need_pieces(p);
    for (int i = 0; i < p->n_pieces; ++i) {
        const Piece *k = &p->pieces[i];
        float fx = k->x + k->f->x, fy = k->y + k->f->y;
        float dx = x < fx ? fx - x : x > fx + k->f->w ? x - fx - k->f->w : 0, dy = y < fy ? fy - y : y > fy + k->f->h ? y - fy - k->f->h : 0;
        float d = dx + dy * 20;
        if (d < best) { best = d; bi = i; }
    }
    Mark2 m = { 0, 0 };
    if (bi >= 0) { m.n = p->pieces[bi].n; m.off = p->pieces[bi].off + char_at(&p->pieces[bi], x); }
    return m;
}

static int selection(Page *p, int *p0, int *c0, int *p1, int *c1)
{
    if (!p->sel_a.n || !p->sel_b.n) return 0;
    need_pieces(p);
    *p0 = piece_of(p, p->sel_a, c0);
    *p1 = piece_of(p, p->sel_b, c1);
    if (*p0 < 0 || *p1 < 0) return 0;
    if (*p0 > *p1 || (*p0 == *p1 && *c0 > *c1)) { int t = *p0; *p0 = *p1; *p1 = t; t = *c0; *c0 = *c1; *c1 = t; }
    return *p0 != *p1 || *c0 != *c1;
}

/* What to put between two neighbouring pieces when they are read as one text */
static const char *between(const Piece *a, const Piece *b)
{
    if (a->block != b->block) return b->block->st->display == D_CELL && (float)(int)(a->y) == (float)(int)(b->y) ? "\t" : "\n";
    if (b->f->y <= a->f->y + 1 && b->f->x > a->f->x + a->f->w + 0.8f && a->f->t[a->f->len - 1] != ' ') return " "; /* the gap is drawn as space */
    if (b->f->y > a->f->y + 1) {
        const char *e = a->f->t + a->f->len;
        for (const Box *q = a->f->box->next; q; q = q->next) if (q->kind == B_BREAK) return "\n";
        return e[-1] == ' ' || e[-1] == '\n' ? "" : a->f->box == b->f->box && b->f->t == e ? "" : " ";
    }
    return "";
}

static int copy_selection(Page *p)
{
    int p0, c0, p1, c1;
    if (!selection(p, &p0, &c0, &p1, &c1)) return 0;
    Buf b = {0};
    for (int i = p0; i <= p1; ++i) {
        const Frag *f = p->pieces[i].f;
        int a = i == p0 ? c0 : 0, e = i == p1 ? c1 : f->len;
        if (i > p0) buf_str(&b, between(&p->pieces[i - 1], &p->pieces[i]));
        buf_add(&b, f->t + a, (size_t)(e > a ? e - a : 0));
    }
    int ok = b.len && sys_clip_set(b.p, b.len) >= 0;
    if (ok) snprintf(g_status, sizeof(g_status), "%d Zeichen kopiert", (int)b.len);
    else strcpy(g_status, "Der Text ist zu lang f\xC3\xBCr die Zwischenablage");
    buf_free(&b);
    g_dirty = 1;
    return 1;
}

static void select_word(Page *p, Mark2 m)
{
    int c, i = piece_of(p, m, &c);
    if (i < 0) return;
    const char *t = p->pieces[i].f->t;
    int a = c, e = c, n = p->pieces[i].f->len;
#define WORDY(ch) (is_alnum((uint8_t)(ch)) || (uint8_t)(ch) >= 0x80 || (ch) == '-' || (ch) == '_')
    while (a > 0 && WORDY(t[a - 1])) --a;
    while (e < n && WORDY(t[e])) ++e;
    p->sel_a = (Mark2){ m.n, p->pieces[i].off + a };
    p->sel_b = (Mark2){ m.n, p->pieces[i].off + e };
}

static void mark_range(const Canvas *v, const Page *p, int p0, int c0, int p1, int c1, uint32_t col)
{
    for (int i = p0; i <= p1 && i < p->n_pieces; ++i) {
        const Piece *k = &p->pieces[i];
        float y = k->y + k->f->y - p->scroll;
        if (y > (float)VH || y + k->f->h < 0) continue;
        int a = i == p0 ? c0 : 0, e = i == p1 ? c1 : k->f->len;
        float x = k->x + k->f->x + font_width(k->f->box->st, k->f->t, a);
        float w = font_width(k->f->box->st, k->f->t + a, e - a);
        if (i < p1 && k[1].block == k->block && k[1].f->y < k->f->y + k->f->h && k[1].f->x > k->f->x) w = k->x + k[1].f->x - x; /* up to the next word */
        cv_fill(v, x, y, w, k->f->h, col);
    }
}

static uint8_t fold(const char *s, size_t i) /* lower case for ASCII and Latin-1 letters in UTF-8 */
{
    uint8_t c = (uint8_t)s[i];
    if (i && (uint8_t)s[i - 1] == 0xC3 && c >= 0x80 && c <= 0x9E && c != 0x97) return (uint8_t)(c + 0x20);
    return (uint8_t)lc(c);
}

static void find_show(void)
{
    Page *p = page();
    if (!p || !g_find.n) return;
    const Piece *k = &p->pieces[g_find.hit[g_find.cur].p0];
    float y = k->y + k->f->y;
    if (y < p->scroll + 40 || y > p->scroll + (float)VH - 80) scroll_to(p, y - (float)VH / 3);
    g_dirty = 1;
}

/* Finds all places. keep: stay at the current hit (new layout), else go to the first one on or below the screen */
static void find_run(int keep)
{
    Page *p = page();
    g_find.n = 0;
    if (!p || !g_find.text || !g_find.text[0]) return;
    need_pieces(p);
    Buf all = {0};
    size_t *at = (size_t *)xmalloc((size_t)(p->n_pieces + 1) * sizeof(size_t)), m = strlen(g_find.text);
    for (int i = 0; i < p->n_pieces; ++i) {
        if (i) buf_str(&all, between(&p->pieces[i - 1], &p->pieces[i]));
        at[i] = all.len;
        buf_add(&all, p->pieces[i].f->t, (size_t)p->pieces[i].f->len);
    }
    int pi = 0;
    for (size_t i = 0; all.p && i + m <= all.len && g_find.n < 5000; ++i) {
        size_t k = 0;
        while (k < m && fold(all.p, i + k) == fold(g_find.text, k)) ++k;
        if (k < m) continue;
        while (pi + 1 < p->n_pieces && at[pi + 1] <= i) ++pi;
        int pe = pi;
        while (pe + 1 < p->n_pieces && at[pe + 1] < i + m) ++pe;
        if (g_find.n == g_find.cap) {
            g_find.cap = g_find.cap ? g_find.cap * 2 : 64;
            g_find.hit = realloc(g_find.hit, (size_t)g_find.cap * sizeof(g_find.hit[0]));
            if (!g_find.hit) { g_find.n = g_find.cap = 0; break; }
        }
        int c0 = (int)(i - at[pi]), c1 = (int)(i + m - at[pe]);
        if (c0 > p->pieces[pi].f->len) c0 = p->pieces[pi].f->len;
        if (c1 > p->pieces[pe].f->len) c1 = p->pieces[pe].f->len;
        g_find.hit[g_find.n].p0 = pi; g_find.hit[g_find.n].c0 = c0;
        g_find.hit[g_find.n].p1 = pe; g_find.hit[g_find.n++].c1 = c1;
        i += m - 1;
    }
    free(at);
    buf_free(&all);
    if (keep) { if (g_find.cur >= g_find.n) g_find.cur = 0; return; }
    g_find.cur = 0;
    for (int i = 0; i < g_find.n; ++i) if (p->pieces[g_find.hit[i].p0].y + p->pieces[g_find.hit[i].p0].f->y >= p->scroll) { g_find.cur = i; break; }
    find_show();
}

static int edit(char **text, int *caret, uint32_t k, int limit);

static void find_open(void)
{
    if (!page()) return;
    if (!g_find.text) g_find.text = strdup("");
    g_find.open = 1;
    g_find.caret = (int)strlen(g_find.text);
    g_bar_focus = 0;
    page()->focus = 0;
    find_run(0);
    g_dirty = 1;
}

static void find_step(int d)
{
    if (!g_find.n) return;
    g_find.cur = (g_find.cur + d + g_find.n) % g_find.n;
    find_show();
}

static void set_zoom(int d) /* 0: normal size */
{
    static const float steps[] = { 0.5f, 0.67f, 0.8f, 0.9f, 1, 1.1f, 1.25f, 1.5f, 1.75f, 2, 2.5f, 3 };
    int i = 0;
    while (i < 11 && steps[i] < g_zoom - 0.01f) ++i;
    i = d ? i + d : 4;
    if (i < 0 || i > 11) return;
    g_zoom = steps[i];
    snprintf(g_status, sizeof(g_status), "Gr\xC3\xB6\xC3\x9F" "e: %d %%", (int)(g_zoom * 100 + 0.5f));
    refresh(page());
    g_dirty = 1;
}

static size_t before_hash(const char *u) { size_t n = 0; while (u[n] && u[n] != '#') ++n; return n; }

/* ===================== Navigation requests ===================== */

static void go(const char *url, char *post, int new_tab)
{
    if (new_tab && g_ntabs < MAX_TABS) {
        g_tab = g_ntabs++;
        memset(tab(), 0, sizeof(Tab));
        tab()->cur = -1;
    }
    snprintf(g_nav_url, sizeof(g_nav_url), "%s", url);
    free(g_nav_post);
    g_nav_post = post;
    g_nav = NAV_OPEN;
    g_nav_tab = g_tab;
    g_cancel = 1;
    g_bar_focus = 0;
    g_dirty = 1;
}

static void step(int d)
{
    Tab *t = tab();
    if (t->cur < 0 || t->cur + d < 0 || t->cur + d >= t->n) return;
    g_nav = d ? NAV_STEP : NAV_RELOAD;
    g_nav_step = d;
    g_nav_tab = g_tab;
    snprintf(g_nav_url, sizeof(g_nav_url), "%s", t->hist[t->cur + d]);
    g_cancel = 1;
}

static void go_typed(const char *s)
{
    char u[URL_MAX];
    while (is_ws(*s)) ++s;
    if (!*s) return;
    if (strstr(s, "://") || istarts(s, "about:")) { if (!url_resolve(u, 0, s)) go(u, 0, 0); else { strcpy(g_status, "Diese Adresse kann der Browser nicht \xC3\xB6" "ffnen"); g_dirty = 1; } return; }
    if (*s == '/') { snprintf(u, sizeof(u), "file://%s", s); go(u, 0, 0); return; }
    int dot = 0, space = 0;
    size_t hl = 0;
    for (const char *p = s; *p; ++p) { if (is_ws(*p)) space = 1; }
    while (s[hl] && s[hl] != '/' && s[hl] != '?' && s[hl] != ':') { if (s[hl] == '.' && hl && s[hl + 1]) dot = 1; ++hl; }
    if (!space && (dot || istarts(s, "localhost"))) {
        char t[URL_MAX];
        snprintf(t, sizeof(t), "https://%s", s);
        if (!url_resolve(u, 0, t)) { go(u, 0, 0); return; }
    }
    Buf b = {0};
    buf_str(&b, "https://html.duckduckgo.com/html/?q=");
    url_encode(&b, s);
    if (b.len < URL_MAX) go(b.p, 0, 0);
    buf_free(&b);
}

static void new_tab(void)
{
    if (g_ntabs >= MAX_TABS) { strcpy(g_status, "Mehr Tabs gehen nicht"); g_dirty = 1; return; }
    go("about:start", 0, 1);
    g_bar[0] = '\0';
    g_bar_focus = 1;
    g_bar_caret = g_bar_all = 0;
}

static void show_url(void)
{
    Page *p = page();
    if (!p || istarts(p->url, "about:")) g_bar[0] = '\0'; else url_display(g_bar, sizeof(g_bar), p->url);
}

static void select_tab(int i)
{
    g_tab = i;
    g_pop.node = 0;
    g_bar_focus = 0;
    g_find.open = g_find.n = 0;
    g_hover[0] = '\0';
    show_url();
    g_dirty = 1;
}

static void close_tab(int i)
{
    if (g_busy) { g_close_tab = i; g_cancel = 1; return; }
    Tab *t = &g_tabs[i];
    page_free(t->page);
    for (int k = 0; k < t->n; ++k) free(t->hist[k]);
    for (; i + 1 < g_ntabs; ++i) g_tabs[i] = g_tabs[i + 1];
    if (--g_ntabs == 0) { g_running = 0; return; }
    select_tab(g_tab >= g_ntabs ? g_ntabs - 1 : g_tab);
}

/* ===================== Forms ===================== */

static Node *closest(Node *n, int tag) { while (n && n->tag != tag) n = n->parent; return n; }

static int is_text_field(const Node *n)
{
    if (n->tag == T_textarea) return 1;
    if (n->tag != T_input) return 0;
    const char *t = attr(n, "type");
    static const char *const no[] = { "submit", "button", "reset", "checkbox", "radio", "hidden", "image", "file", "range", "color", 0 };
    for (int i = 0; t && no[i]; ++i) if (ieq(t, no[i])) return 0;
    return 1;
}

static const char *field_value(const Node *n)
{
    if (n->value) return n->value;
    if (n->tag == T_textarea) return n->first && n->first->is_text ? n->first->text : "";
    const char *v = attr(n, "value");
    return v ? v : "";
}

/* Tells scripts about a changed field when it loses the focus */
static void commit_field(Page *p)
{
    Node *n = p->focus;
    if (n && p->edited) { p->edited = 0; script_event(p, n, "change", 0); }
}

static void focus_field(Page *p, Node *n)
{
    Node *old = p->focus;
    if (old && old != n) { commit_field(p); p->focus = 0; script_event(p, old, "blur", "{b:0}"); script_event(p, old, "focusout", 0); }
    p->focus = n;
    if (n && old != n) { script_event(p, n, "focus", "{b:0}"); script_event(p, n, "focusin", 0); if (p->focus != n) return; }
    if (n) {
        g_bar_focus = 0;
        if (is_text_field(n)) {
            if (!n->value) n->value = strdup(field_value(n));
            p->caret = (int)strlen(n->value);
        }
    }
    g_dirty = 1;
}

static void pair(Buf *b, const char *k, const char *v)
{
    if (b->len) buf_ch(b, '&');
    url_encode(b, k);
    buf_ch(b, '=');
    url_encode(b, v);
}

static void submit(Page *p, Node *form, const Node *by)
{
    char url[URL_MAX];
    const char *act = by && attr(by, "formaction") ? attr(by, "formaction") : attr(form, "action"), *m = attr(form, "method");
    if (by && attr(by, "formmethod")) m = attr(by, "formmethod");
    if (url_resolve(url, act && *act ? p->doc.base : p->url, act ? act : "")) { strcpy(g_status, "Das Formular hat kein g\xC3\xBCltiges Ziel"); g_dirty = 1; return; }
    if (url_is_secure(p->url) && !url_is_secure(url)) { strcpy(g_status, "Blockiert: Formular w\xC3\xBCrde unverschl\xC3\xBCsselt gesendet"); g_dirty = 1; return; }
    if (p->focus) p->focus = 0;
    Buf b = {0};
    for (Node *n = form->first; n; n = node_next(n, form)) {
        const char *name = n->is_text ? 0 : attr(n, "name"), *t;
        if (!name || !*name || !is_control(n) || attr(n, "disabled")) continue;
        t = attr(n, "type");
        if (n->tag == T_select) {
            if (!n->picked) continue;
            const char *v = attr(n->picked, "value");
            Buf l = {0};
            char s[256];
            if (!v) { node_text(n->picked, &l); squeeze(s, sizeof(s), l.p ? l.p : ""); v = s; }
            pair(&b, name, v);
            buf_free(&l);
        } else if (n->tag == T_button || (t && (ieq(t, "submit") || ieq(t, "button") || ieq(t, "reset") || ieq(t, "image")))) {
            if (n == by) pair(&b, name, field_value(n));
        } else if (t && (ieq(t, "checkbox") || ieq(t, "radio"))) {
            if (n->checked) pair(&b, name, attr(n, "value") ? attr(n, "value") : "on");
        } else if (!(t && ieq(t, "file"))) {
            pair(&b, name, field_value(n));
        }
    }
    if (!b.p) buf_add(&b, "", 0);
    if (m && ieq(m, "post")) { go(url, b.p, 0); return; }
    char *q = strchr(url, '?'), *h = strchr(url, '#');
    if (h) *h = '\0';
    if (q) *q = '\0';
    size_t ul = strlen(url);
    if (ul + b.len + 2 < sizeof(url)) {
        url[ul] = '?';
        strcpy(url + ul + 1, b.p);
        go(url, 0, 0);
    } else { strcpy(g_status, "Die Eingaben sind zu lang"); g_dirty = 1; }
    buf_free(&b);
}

/* A button or Enter: scripts may check or replace the submission */
static void submit_event(Page *p, Node *form, Node *by)
{
    if (!script_event(p, form, "submit", 0)) submit(p, form, by);
}

static Node *default_button(Node *form)
{
    for (Node *n = form->first; n; n = node_next(n, form)) {
        const char *t = n->is_text ? 0 : attr(n, "type");
        if ((n->tag == T_input && t && (ieq(t, "submit") || ieq(t, "image"))) || (n->tag == T_button && (!t || ieq(t, "submit")))) return n;
    }
    return 0;
}

static void open_popup(Page *p, Node *n)
{
    float x, y;
    Box *b = find_box(p->root, n, &x, &y);
    if (!b) return;
    memset(&g_pop, 0, sizeof(g_pop));
    g_pop.node = n;
    float w = b->w;
    for (Node *o = n->first; o && g_pop.n < 200; o = node_next(o, n)) {
        if (o->tag != T_option || attr(o, "disabled")) continue;
        Buf l = {0};
        char s[200];
        node_text(o, &l);
        squeeze(s, sizeof(s), l.p ? l.p : "");
        buf_free(&l);
        w = fmax2(w, font_width(&UI, s, (int)strlen(s)) + 24);
        if (o == n->picked) g_pop.first = g_pop.n;
        g_pop.opt[g_pop.n++] = o;
    }
    g_pop.rows = g_pop.n < 14 ? g_pop.n : 14;
    if (g_pop.first > g_pop.n - g_pop.rows) g_pop.first = g_pop.n - g_pop.rows;
    g_pop.w = (int)fmin2(w, 420);
    g_pop.x = (int)x;
    int top = TABS_H + BAR_H, sy = (int)(y - p->scroll) + top, h = g_pop.rows * 24 + 2;
    g_pop.y = sy + (int)b->h;
    if (g_pop.y + h > H - STATUS_H) g_pop.y = sy - h > top ? sy - h : H - STATUS_H - h;
    if (g_pop.x + g_pop.w > VW) g_pop.x = VW - g_pop.w;
    if (g_pop.x < 0) g_pop.x = 0;
    g_dirty = 1;
}

/* ===================== Input ===================== */


/* Gives an event to the scripts of the page; 1 = they do not want the usual reaction */
static int script_event(Page *p, Node *n, const char *type, const char *init)
{
    if (!p->js || !n) return 0;
    int r = js_event(p->js, n, type, init);
    if (g_js_note[0]) { snprintf(g_status, sizeof(g_status), "%s", g_js_note); g_js_note[0] = '\0'; }
    refresh(p);
    return r;
}

static void click_node(Page *p, Node *hit, int depth)
{
    if (depth && script_event(p, hit, "click", 0)) return;
    for (Node *n = hit; n; n = n->parent) {
        if (n->is_text) continue;
        if (is_control(n)) {
            const char *t = attr(n, "type");
            if (attr(n, "disabled")) return;
            if (is_text_field(n)) { focus_field(p, n); return; }
            if (n->tag == T_select) { p->focus = 0; open_popup(p, n); return; }
            if (n->tag == T_input && t && ieq(t, "checkbox")) { n->checked = !n->checked; g_dirty = 1; p->dirty = 1; script_event(p, n, "input", 0); script_event(p, n, "change", 0); refresh(p); return; }
            if (n->tag == T_input && t && ieq(t, "radio")) {
                Node *form = closest(n, T_form), *scope = form ? form : p->doc.root;
                const char *nm = attr(n, "name");
                for (Node *x = scope->first; x; x = node_next(x, scope))
                    if (x->tag == T_input && attr(x, "type") && ieq(attr(x, "type"), "radio") && nm && attr(x, "name") && !strcmp(attr(x, "name"), nm)) x->checked = 0;
                n->checked = 1;
                g_dirty = 1;
                p->dirty = 1;
                script_event(p, n, "input", 0);
                script_event(p, n, "change", 0);
                refresh(p);
                return;
            }
            Node *form = closest(n, T_form);
            if (form && t && ieq(t, "reset")) {
                for (Node *x = form->first; x; x = node_next(x, form)) { free(x->value); x->value = 0; x->checked = 0; }
                init_forms(p);
                g_dirty = 1;
            } else if (form && !(t && ieq(t, "button"))) submit_event(p, form, n);
            else if (!p->js) { strcpy(g_status, "Diese Schaltfl\xC3\xA4" "che braucht JavaScript"); g_dirty = 1; }
            return;
        }
        if (n->tag == T_label && depth == 0) {
            const char *id = attr(n, "for");
            Node *scope = id ? p->doc.root : n;
            for (Node *x = scope->first; x; x = node_next(x, scope))
                if (!x->is_text && is_control(x) && (!id || (attr(x, "id") && !strcmp(attr(x, "id"), id)))) { click_node(p, x, 1); return; }
        }
        if (n->tag == T_summary && n->parent && n->parent->tag == T_details) {
            Node *d = n->parent;
            attr_set(&p->dom, d, "open", attr(d, "open") ? 0 : "");
            restyle(p);
            scroll_to(p, p->scroll);
            return;
        }
        if ((n->tag == T_a || n->tag == T_area) && attr(n, "href")) {
            const char *h = attr(n, "href");
            char u[URL_MAX];
            if (istarts(h, "javascript:")) {
                if (!p->js) strcpy(g_status, "Dieser Link braucht JavaScript");
                else { (void)js_code_attr(p->js, h + 11); refresh(p); }
            }
            else if (ieq(h, "about:save") && p->dl) { save_download(p); return; }
            else if (istarts(h, "mailto:")) snprintf(g_status, sizeof(g_status), "E-Mail-Adresse: %s", h + 7);
            else if (url_resolve(u, p->doc.base, h)) strcpy(g_status, "Diesen Link kann der Browser nicht \xC3\xB6" "ffnen");
            else {
                size_t a = before_hash(u), b = before_hash(p->url);
                if (u[a] == '#' && a == b && !strncmp(u, p->url, a)) { host_push(p, u, 0); (void)scroll_to_id(p, p->url); script_event(p, p->doc.root, "hashchange", "{w:1}"); return; }
                if (attr(n, "download")) g_nav_save = 1;
                go(u, 0, attr(n, "target") && ieq(attr(n, "target"), "_blank"));
            }
            g_dirty = 1;
            return;
        }
    }
    if (p->focus) { focus_field(p, 0); g_dirty = 1; }
}

static void popup_click(int x, int y)
{
    int i = (y - g_pop.y - 1) / 24;
    if (x >= g_pop.x && x < g_pop.x + g_pop.w && y > g_pop.y && i >= 0 && i < g_pop.rows) {
        Node *n = g_pop.node;
        n->picked = g_pop.opt[g_pop.first + i];
        g_pop.node = 0;
        script_event(page(), n, "input", 0);
        script_event(page(), n, "change", 0);
    }
    g_pop.node = 0;
    g_dirty = 1;
}

/* ===================== What scripts can do with the page (js.c) ===================== */

static Tab *tab_of(const Page *p) { for (int i = 0; i < g_ntabs; ++i) if (g_tabs[i].page == p) return &g_tabs[i]; return 0; }

void host_dirty(void *pg, int what) /* 0 content, 1 style sheets, 2 a new script file */
{
    Page *p = (Page *)pg;
    if (what == 2) { if (p->scripts_done) p->scripts_done = 2; return; }
    p->dirty = 1;
    if (what) p->css_dirty = 1;
}
void host_layout(void *pg) { refresh((Page *)pg); }
Sheet *host_sheet(void *pg) { return ((Page *)pg)->sheet; }
int host_user_gesture(void) { return g_gesture; }

int host_rect(void *pg, const Node *n, float r[4])
{
    Page *p = (Page *)pg;
    float x, y;
    refresh(p);
    font_use(css_faces(p->sheet));
    Box *b = p->root ? find_box(p->root, n, &x, &y) : 0;
    r[0] = r[1] = r[2] = r[3] = 0;
    if (!b) return 0;
    float w = b->w, h = b->h;
    if (b->kind == B_INLINE) { /* union of its fragments */
        const Box *q = b;
        while (q && !q->inl_ctx) q = q->parent;
        float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f, fx = 0, fy = 0;
        for (const Frag *f = q ? q->frags : 0; f; f = f->next)
            for (const Box *t = f->box; t && t != q; t = t->parent) if (t == b) {
                if (x1 < -1e8f) { fx = f->x; fy = f->y; }
                x0 = fmin2(x0, f->x); y0 = fmin2(y0, f->y); x1 = fmax2(x1, f->x + f->w); y1 = fmax2(y1, f->y + f->h);
                break;
            }
        if (x1 < x0) return 0;
        x += x0 - fx;
        y += y0 - fy;
        w = x1 - x0;
        h = y1 - y0;
    }
    int fixed = 0;
    for (const Box *q = b; q; q = q->parent) if (q->kind == B_BLOCK && q->st->position == POS_FIXED) fixed = 1;
    r[0] = x / g_zoom;
    r[1] = (y - (fixed ? 0 : p->scroll)) / g_zoom;
    r[2] = w / g_zoom;
    r[3] = h / g_zoom;
    return 1;
}

void host_view(void *pg, float r[5])
{
    Page *p = (Page *)pg;
    r[0] = (float)VW / g_zoom;
    r[1] = (float)VH / g_zoom;
    r[2] = p->scroll / g_zoom;
    r[3] = p->root ? p->root->vy1 / g_zoom : r[1];
    r[4] = 0;
}

void host_scroll(void *pg, float y) { Page *p = (Page *)pg; refresh(p); if (p->root) scroll_to(p, y * g_zoom); }

void host_navigate(void *pg, const char *url, int how)
{
    Tab *t = tab_of((Page *)pg);
    if (!t) return;
    if (how == 3) { go(url, 0, 1); return; }
    int i = (int)(t - g_tabs), keep = g_tab;
    if (g_nav != NAV_NONE && g_gesture == 0 && g_nav_tab == i && g_nav != NAV_OPEN) return;
    if (how == 2) { if (i == g_tab) step(0); return; }
    if (istarts(url, "file:") && !istarts(((Page *)pg)->url, "file:")) return;
    size_t a = before_hash(url), b = before_hash(((Page *)pg)->url);
    if (url[a] == '#' && a == b && !strncmp(url, ((Page *)pg)->url, a)) { host_push(pg, url, how == 1); (void)scroll_to_id((Page *)pg, url); return; }
    g_tab = i;
    go(url, 0, 0);
    g_tab = keep;
    g_nav_replace = how == 1;
}

void host_history(void *pg, int delta) { if (page() == (Page *)pg) step(delta); }
int host_history_length(void *pg) { Tab *t = tab_of((Page *)pg); return t ? t->n : 1; }

void host_push(void *pg, const char *url, int replace)
{
    Page *p = (Page *)pg;
    Tab *t = tab_of(p);
    snprintf(p->url, sizeof(p->url), "%s", url);
    if (!t || t->cur < 0) return;
    if (!replace) {
        t->pos[t->cur] = p->scroll;
        for (int i = t->cur + 1; i < t->n; ++i) free(t->hist[i]);
        t->n = t->cur + 1;
        if (t->n == MAX_HIST) {
            free(t->hist[0]);
            memmove(t->hist, t->hist + 1, (MAX_HIST - 1) * sizeof(char *));
            memmove(t->pos, t->pos + 1, (MAX_HIST - 1) * sizeof(float));
            --t->n;
        }
        t->cur = t->n++;
        t->hist[t->cur] = 0;
        t->pos[t->cur] = 0;
    }
    free(t->hist[t->cur]);
    t->hist[t->cur] = strdup(p->url);
    if (p == page() && !g_bar_focus) show_url();
    g_dirty = 1;
}

void host_title(void *pg, const char *t) { squeeze(((Page *)pg)->title, sizeof(((Page *)pg)->title), t); g_dirty = 1; }
void host_focus(void *pg, Node *n) { Page *p = (Page *)pg; if (!n || is_text_field(n)) focus_field(p, n); }
Node *host_focused(void *pg) { return ((Page *)pg)->focus; }
void host_submit(void *pg, Node *form, Node *by) { submit((Page *)pg, form, by); }
void host_message(void *pg, const char *text) { (void)pg; snprintf(g_status, sizeof(g_status), "Meldung der Seite: %s", text); g_dirty = 1; }
const char *host_value(Node *n) { return field_value(n); }
void host_set_value(void *pg, Node *n, const char *v)
{
    Page *p = (Page *)pg;
    char *t = strdup(v);
    if (!t) return;
    free(n->value);
    n->value = t;
    if (p->focus == n) p->caret = (int)strlen(t);
    g_dirty = 1;
}

/* Starts JavaScript for a page and runs one script at a time, so that the page shows up early */
static int run_script(void)
{
    Page *p = page();
    if (!p || p->scripts_done == 1 || !g_js_on || p->building) return 0;
    if (!p->js) {
        int any = 0;
        for (Node *n = p->doc.root; n && !any; n = node_next(n, p->doc.root)) {
            if (n->tag == T_script) any = 1;
            for (const Attr *a = n->attrs; a && !any; a = a->next) any = a->name[0] == 'o' && a->name[1] == 'n' && a->name[2];
        }
        if (!any) { p->scripts_done = 1; return 0; }
        p->js = js_open(p, &p->doc, p->url);
        if (!p->js) { p->scripts_done = 1; return 0; }
    }
    Node *next = 0;
    int late = 0;
    for (int round = 0; round < 2 && !next; ++round) /* first the normal ones, then defer, async and modules */
        for (Node *n = p->doc.root; n && !next; n = node_next(n, p->doc.root)) {
            if (n->tag != T_script || n->started || n->in_svg) continue;
            const char *t = attr(n, "type");
            int module = t && ieq(t, "module");
            if ((t && *t && !module && !istr(t, "javascript") && !istr(t, "ecmascript")) || attr(n, "nomodule") || (!attr(n, "src") && !n->first)) { n->started = 1; continue; }
            if (!round && (module || (attr(n, "src") && (attr(n, "defer") || attr(n, "async"))))) { late = 1; continue; }
            next = n;
        }
    (void)late;
    if (!next) {
        int first = !p->scripts_done;
        p->scripts_done = 1;
        if (!first) return 0;
        (void)js_event(p->js, p->doc.root, "DOMContentLoaded", "{d:1}");
        (void)js_event(p->js, p->doc.root, "load", "{w:1,b:0}");
        refresh(p);
        return 1;
    }
    next->started = 1;
    const char *src = attr(next, "src"), *t = attr(next, "type");
    int module = t && ieq(t, "module");
    ++g_busy;
    if (src) {
        char u[URL_MAX];
        Resp r;
        g_cancel = 0;
        if (!url_resolve(u, p->doc.base, src)) {
            if (url_is_secure(p->url) && istarts(u, "http://")) { char k[URL_MAX]; snprintf(k, sizeof(k), "https://%s", u + 7); strcpy(u, k); }
            set_status("Lade Skript von", u);
            int st = web_fetch(&r, u, 0, p->url), ok = st >= 200 && st < 300 && !istr(r.ctype, "html");
            if (ok) {
                size_t n;
                char *code = to_utf8(r.body, r.len, r.charset[0] ? r.charset : "utf-8", &n);
                (void)js_run(p->js, code ? code : "", n, u, module, next);
                free(code);
            }
            resp_free(&r);
            g_status[0] = '\0';
            if (g_running) (void)js_event(p->js, next, ok ? "load" : "error", "{b:0}");
        }
    } else {
        Buf b = {0};
        node_text(next, &b);
        (void)js_run(p->js, b.p ? b.p : "", b.len, p->url, module, next);
        buf_free(&b);
    }
    --g_busy;
    if (g_js_note[0]) { snprintf(g_status, sizeof(g_status), "%s", g_js_note); g_js_note[0] = '\0'; }
    refresh(p);
    return 1;
}

static void toggle_js(void)
{
    g_js_on = !g_js_on;
    g_hide_overlays = !g_js_on;
    strcpy(g_status, g_js_on ? "JavaScript ist an" : "JavaScript ist aus");
    if (page() && tab()->cur >= 0) step(0);
    g_dirty = 1;
}

enum { BTN_BACK = 8, BTN_FWD = 40, BTN_RELOAD = 72, BTN_HOME = 104, BAR_X = 140, BAR_R = 178 /* room right of the address */ };

#define FIND_W 420
#define FIND_H 36
static void on_drag(int x, int y);

static void on_click(int x, int y)
{
    Page *p = page();
    if (g_pop.node) { popup_click(x, y); return; }
    if (y < TABS_H) {
        int tw = (W - 40) / g_ntabs;
        if (tw > 200) tw = 200;
        int i = x / tw;
        if (i < g_ntabs) { if (x > (i + 1) * tw - 24) close_tab(i); else if (i != g_tab) select_tab(i); }
        else if (x < g_ntabs * tw + 34) new_tab();
        return;
    }
    if (y < TABS_H + BAR_H) {
        if (x >= BTN_BACK && x < BTN_BACK + 28) step(-1);
        else if (x >= BTN_FWD && x < BTN_FWD + 28) step(1);
        else if (x >= BTN_RELOAD && x < BTN_RELOAD + 28) { if (g_loading) g_cancel = 1; else step(0); }
        else if (x >= BTN_HOME && x < BTN_HOME + 28) go("about:start", 0, 0);
        else if (x >= W - 38) mark_toggle();
        else if (x >= W - 70) toggle_js();
        else if (x >= W - 102) { if (g_find.open) g_find.open = 0; else find_open(); }
        else if (x >= W - 134) set_zoom(1);
        else if (x >= W - 166) set_zoom(-1);
        else if (x >= BAR_X) { g_bar_focus = 1; g_bar_all = 1; g_bar_caret = (int)strlen(g_bar); if (p) p->focus = 0; }
        g_dirty = 1;
        return;
    }
    if (!p || y >= H - STATUS_H) return;
    int py = y - TABS_H - BAR_H;
    g_bar_focus = 0;
    if (g_find.open && y >= H - STATUS_H - FIND_H && x >= VW - FIND_W) {
        int fx = x - (VW - FIND_W);
        if (fx >= FIND_W - 34) g_find.open = 0;
        else if (fx >= FIND_W - 64) find_step(1);
        else if (fx >= FIND_W - 94) find_step(-1);
        g_dirty = 1;
        return;
    }
    g_ptr.down = 1;
    g_ptr.moved = 0;
    g_ptr.bar = x >= VW;
    if (g_ptr.bar) { on_drag(x, y); return; }
    int twice = sys_uptime() - g_ptr.t < 450 && g_ptr.x - x < 4 && x - g_ptr.x < 4 && g_ptr.y - y < 4 && y - g_ptr.y < 4;
    g_ptr.x = x;
    g_ptr.y = y;
    g_ptr.t = sys_uptime();
    font_use(css_faces(p->sheet));
    p->sel_a = mark_at(p, (float)x, (float)py + p->scroll);
    p->sel_b = (Mark2){ 0, 0 };
    if (twice) select_word(p, p->sel_a);
    if (p->js && (js_wants(p->js, "mousedown") || js_wants(p->js, "pointerdown"))) {
        char at[80];
        Node *n = hit_test(p->root, (float)x, (float)py + p->scroll, p->scroll);
        snprintf(at, sizeof(at), "{x:%d,y:%d}", (int)((float)x / g_zoom), (int)((float)py / g_zoom));
        (void)script_event(p, n, "pointerdown", at);
        (void)script_event(p, n, "mousedown", at);
    }
    g_dirty = 1;
}

/* Button released: only now a press counts as a click, before it could still become a selection */
static void on_release(int x, int y)
{
    Page *p = page();
    int was = g_ptr.down && !g_ptr.bar, moved = g_ptr.moved;
    g_ptr.down = 0;
    if (!was || !p) return;
    int py = g_ptr.y - TABS_H - BAR_H;
    char at[80];
    (void)x; (void)y;
    snprintf(at, sizeof(at), "{x:%d,y:%d}", (int)((float)g_ptr.x / g_zoom), (int)((float)py / g_zoom));
    font_use(css_faces(p->sheet));
    Node *n = hit_test(p->root, (float)g_ptr.x, (float)py + p->scroll, p->scroll);
    if (n && p->js && (js_wants(p->js, "mouseup") || js_wants(p->js, "pointerup"))) { (void)script_event(p, n, "pointerup", at); (void)script_event(p, n, "mouseup", at); }
    if (n && !moved && !script_event(p, n, "click", at)) click_node(p, n, 0);
    g_dirty = 1;
}

static void on_drag(int x, int y) /* pointer moves with the button held */
{
    Page *p = page();
    if (!p) return;
    int py = y - TABS_H - BAR_H;
    if (g_ptr.bar) { /* the thumb centres on the pointer */
        scroll_to(p, (float)py / (float)VH * p->root->vy1 - (float)VH / 2);
        return;
    }
    if (!g_ptr.moved && x - g_ptr.x < 5 && g_ptr.x - x < 5 && y - g_ptr.y < 5 && g_ptr.y - y < 5) return;
    g_ptr.moved = 1;
    if (py < 0) scroll_to(p, p->scroll - 25);
    if (py > VH) scroll_to(p, p->scroll + 25);
    font_use(css_faces(p->sheet));
    p->sel_b = mark_at(p, (float)x, (float)py + p->scroll);
    g_dirty = 1;
}

static void on_hover(int x, int y)
{
    Page *p = page();
    char t[URL_MAX] = "";
    int py = y - TABS_H - BAR_H;
    if (p && p->root && py >= 0 && py < VH && x < VW && !g_pop.node) {
        font_use(css_faces(p->sheet));
        Node *n = hit_test(p->root, (float)x, (float)py + p->scroll, p->scroll);
        for (Node *a = n; a; a = a->parent) if (a->tag == T_a && attr(a, "href")) { char u[URL_MAX]; if (!url_resolve(u, p->doc.base, attr(a, "href"))) url_display(t, sizeof(t), u); break; }
        if (n && p->js && n != p->over) {
            char at[80];
            Node *old = p->over;
            snprintf(at, sizeof(at), "{x:%d,y:%d}", (int)((float)x / g_zoom), (int)((float)py / g_zoom));
            p->over = n;
            if (js_wants(p->js, "mouseover") || js_wants(p->js, "mouseout") || js_wants(p->js, "mouseenter") || js_wants(p->js, "mouseleave") || js_wants(p->js, "pointerenter")) {
                if (old) (void)script_event(p, old, "mouseout", at);
                (void)script_event(p, n, "mouseover", at);
            }
        }
        if (n && p->js && js_wants(p->js, "mousemove")) {
            char at[80];
            snprintf(at, sizeof(at), "{x:%d,y:%d}", (int)((float)x / g_zoom), (int)((float)py / g_zoom));
            (void)script_event(p, n, "mousemove", at);
        }
    }
    if (strcmp(t, g_hover)) { strcpy(g_hover, t); g_dirty = 1; }
}

/* Edits a UTF-8 text; returns 1 if the key was used */
static int edit(char **text, int *caret, uint32_t k, int limit)
{
    char *s = *text;
    int n = (int)strlen(s), c = *caret;
    if (c > n) c = n;
    char ins[4] = "";
    if (k == KEY_LEFT)  { if (c > 0) --c; while (c > 0 && ((uint8_t)s[c] & 0xC0) == 0x80) --c; *caret = c; return 1; }
    if (k == KEY_RIGHT) { if (c < n) ++c; while (c < n && ((uint8_t)s[c] & 0xC0) == 0x80) ++c; *caret = c; return 1; }
    if (k == KEY_HOME)  { *caret = 0; return 1; }
    if (k == KEY_END)   { *caret = n; return 1; }
    if (k == '\b' || k == 127) {
        int a = c, b = c;
        if (k == '\b') { if (a > 0) --a; while (a > 0 && ((uint8_t)s[a] & 0xC0) == 0x80) --a; }
        else { if (b < n) ++b; while (b < n && ((uint8_t)s[b] & 0xC0) == 0x80) ++b; }
        memmove(s + a, s + b, (size_t)(n - b) + 1);
        *caret = a;
        return 1;
    }
    static char clip[65536];
    const char *add = ins;
    if (k == 22) { /* Ctrl+V */
        int m = sys_clip_get(clip, sizeof(clip));
        if (m <= 0) return 1;
        clip[m < (int)sizeof(clip) ? m : (int)sizeof(clip) - 1] = '\0';
        add = clip;
    } else if ((k >= 32 && k < 127) || k == '\n') { ins[0] = (char)k; }
    else if (k >= 0xA0 && k <= 0xFF) { ins[0] = (char)(0xC0 | (k >> 6)); ins[1] = (char)(0x80 | (k & 63)); }
    else return 0;
    int m = (int)strlen(add);
    if (n + m > limit) return 1;
    char *t = (char *)realloc(s, (size_t)(n + m) + 1);
    if (!t) return 1;
    memmove(t + c + m, t + c, (size_t)(n - c) + 1);
    memcpy(t + c, add, (size_t)m);
    *text = t;
    *caret = c + m;
    return 1;
}

static void next_field(Page *p)
{
    Node *n = p->focus ? node_next(p->focus, p->doc.root) : p->doc.root;
    for (int round = 0; round < 2; ++round, n = p->doc.root)
        for (; n; n = node_next(n, p->doc.root)) {
            float x, y;
            if (n->is_text || !is_text_field(n) || attr(n, "disabled") || !find_box(p->root, n, &x, &y)) continue;
            focus_field(p, n);
            if (y < p->scroll || y > p->scroll + (float)VH - 40) scroll_to(p, y - (float)VH / 3);
            return;
        }
}

static void on_key(uint32_t k)
{
    Page *p = page();
    g_dirty = 1;
    if (k == 27) { g_pop.node = 0; g_bar_focus = 0; if (p) p->focus = 0; if (g_loading) g_cancel = 1; g_find.open = 0; if (p) { p->sel_a.n = 0; show_url(); } return; }
    if (k == 12) { g_bar_focus = 1; g_bar_all = 1; g_bar_caret = (int)strlen(g_bar); if (p) p->focus = 0; return; } /* Ctrl+L */
    if (k == 14) { new_tab(); return; }         /* Ctrl+N */
    if (k == 23) { close_tab(g_tab); return; }  /* Ctrl+W */
    if (k == 4)  { mark_toggle(); return; }     /* Ctrl+D */
    if (k == 6)  { find_open(); return; }       /* Ctrl+F */
    if (k == KEY_CTRL_S && p && istarts(p->url, "http")) { g_nav_save = 1; go(p->url, 0, 0); return; } /* Ctrl+S */
    if (k == KEY_CTRL_R) { step(0); return; }           /* Ctrl+R */
    if (k == KEY_ZOOM_IN) { set_zoom(1); return; }
    if (k == KEY_ZOOM_OUT) { set_zoom(-1); return; }
    if (k == KEY_ZOOM_NONE) { set_zoom(0); return; }
    if (g_find.open && !g_bar_focus && !(p && p->focus)) {
        if (k == '\n' || k == KEY_DOWN) { find_step(1); return; }
        if (k == KEY_UP) { find_step(-1); return; }
        if (k == KEY_PGUP || k == KEY_PGDN || k == 3) goto page_keys;
        if (edit(&g_find.text, &g_find.caret, k, 200) && k != KEY_LEFT && k != KEY_RIGHT && k != KEY_HOME && k != KEY_END) find_run(0);
        return;
    }
    if (g_bar_focus) {
        if (k == 3) { sys_clip_set(g_bar, strlen(g_bar)); return; }
        if (k == '\n') { char t[URL_MAX]; strcpy(t, g_bar); go_typed(t); return; }
        if (k == '\t') return;
        if (g_bar_all && (k == '\b' || k == 127 || k == 22 || k >= 32)) { g_bar[0] = '\0'; g_bar_caret = 0; }
        g_bar_all = 0;
        char *t = strdup(g_bar);
        if (t && edit(&t, &g_bar_caret, k, URL_MAX - 2)) {
            char *w = g_bar;
            for (const char *s = t; *s; ++s) if (*s != '\n') *w++ = *s;
            *w = '\0';
        }
        free(t);
        return;
    }
page_keys:
    if (!p) return;
    if (k == 3 && copy_selection(p)) return;    /* Ctrl+C */
    if (p->js && (js_wants(p->js, "keydown") || js_wants(p->js, "keypress") || js_wants(p->js, "keyup"))) {
        char init[64];
        Node *n = p->focus ? p->focus : p->doc.body;
        snprintf(init, sizeof(init), "{k:%d}", (int)k);
        int no = script_event(p, n, "keydown", init);
        if (!no && k >= 32) no = script_event(p, n, "keypress", init);
        (void)script_event(p, n, "keyup", init);
        if (no) return;
    }
    if (k == 1 && !p->focus) {                  /* Ctrl+A */
        need_pieces(p);
        if (p->n_pieces) {
            const Piece *z = &p->pieces[p->n_pieces - 1];
            p->sel_a = (Mark2){ p->pieces[0].n, 0 };
            p->sel_b = (Mark2){ z->n, z->off + z->f->len };
        }
        return;
    }
    if (k == '\t') { next_field(p); return; }
    if (p->focus && is_text_field(p->focus)) {
        if (k == '\n' && p->focus->tag == T_input) {
            Node *form = closest(p->focus, T_form);
            if (form) { commit_field(p); submit_event(p, form, default_button(form)); }
            return;
        }
        if (k == 3 && p->focus->value) { sys_clip_set(p->focus->value, strlen(p->focus->value)); return; }
        if (!p->focus->value) p->focus->value = strdup(field_value(p->focus));
        if (edit(&p->focus->value, &p->caret, k, INPUT_MAX)) {
            if (k != KEY_LEFT && k != KEY_RIGHT && k != KEY_HOME && k != KEY_END) { p->edited = 1; (void)script_event(p, p->focus, "input", 0); }
            return;
        }
    }
    if (k == KEY_DOWN) scroll_to(p, p->scroll + 48);
    else if (k == KEY_UP) scroll_to(p, p->scroll - 48);
    else if (k == KEY_PGDN || k == ' ') scroll_to(p, p->scroll + (float)VH - 60);
    else if (k == KEY_PGUP) scroll_to(p, p->scroll - (float)VH + 60);
    else if (k == KEY_HOME) scroll_to(p, 0);
    else if (k == KEY_END) scroll_to(p, 1e9f);
    else if (k == '\b' || k == KEY_LEFT) step(-1);
    else if (k == KEY_RIGHT) step(1);
}

/* ===================== Drawing ===================== */

#define C_BG    0xFF101A2Cu
#define C_TAB   0xFF1C2A44u
#define C_FIELD 0xFF0A1220u
#define C_LINE  0xFF2E4266u
#define C_TEXT  0xFFE6EDF7u
#define C_DIM   0xFF8FA3C4u
#define C_ACC   0xFF38BDF8u

static void label(const Canvas *c, const Style *st, int x, int y, int w, const char *s, uint32_t col)
{
    Canvas k = *c;
    if (x + w < k.x1) k.x1 = x + w;
    if (x > k.x0) k.x0 = x;
    if (k.x0 < k.x1) (void)cv_text(&k, st, (float)x, (float)y, s, (int)strlen(s), col);
}

static void icon(const Canvas *c, int x, const char *s, int on)
{
    Style st = UI;
    st.font_px = 20;
    float w = font_width(&st, s, (int)strlen(s));
    (void)cv_text(c, &st, (float)x + (28 - w) / 2, TABS_H + 27, s, (int)strlen(s), on ? C_TEXT : 0xFF4A5C7Eu);
}

static void draw(void)
{
    Canvas c = { g_px, W, 0, 0, W, H };
    Page *p = page();
    int top = TABS_H + BAR_H;

    cv_fill(&c, 0, 0, (float)W, (float)top, C_BG);
    int tw = (W - 40) / g_ntabs;
    if (tw > 200) tw = 200;
    for (int i = 0; i < g_ntabs; ++i) {
        const char *t = g_tabs[i].page ? (g_tabs[i].page->title[0] ? g_tabs[i].page->title : g_tabs[i].page->url) : "Neuer Tab";
        if (i == g_tab) { cv_fill(&c, (float)(i * tw), 2, (float)tw - 2, TABS_H - 2, C_TAB); cv_fill(&c, (float)(i * tw), 2, (float)tw - 2, 2, C_ACC); }
        label(&c, &UI, i * tw + 10, 21, tw - 38, t, i == g_tab ? C_TEXT : C_DIM);
        label(&c, &UI, (i + 1) * tw - 20, 21, 16, "\xC3\x97", C_DIM);
    }
    if (g_ntabs < MAX_TABS) label(&c, &UIB, g_ntabs * tw + 10, 21, 20, "+", C_TEXT);

    cv_fill(&c, 0, TABS_H, (float)W, BAR_H, C_TAB);
    icon(&c, BTN_BACK, "\xE2\x86\x90", tab()->cur > 0);
    icon(&c, BTN_FWD, "\xE2\x86\x92", tab()->cur + 1 < tab()->n);
    icon(&c, BTN_RELOAD, g_loading ? "\xE2\x9C\x95" : "\xE2\x86\xBB", 1);
    icon(&c, BTN_HOME, "\xE2\x8C\x82", 1);
    int bw = W - BAR_X - BAR_R;
    cv_round(&c, BAR_X, TABS_H + 6, (float)bw, BAR_H - 12, 6, g_bar_focus ? C_ACC : C_LINE);
    cv_round(&c, BAR_X + 1, TABS_H + 7, (float)bw - 2, BAR_H - 14, 5, C_FIELD);
    int tx = BAR_X + 10, base = TABS_H + 25;
    if (!g_bar_focus && p && istarts(p->url, "http")) {
        int sec = url_is_secure(p->url) && !p->failed;
        const char *s = p->failed ? "Nicht geladen" : sec ? "Sicher" : "Unverschl\xC3\xBCsselt";
        label(&c, &UI, tx, base, 120, s, sec ? 0xFF4ADE80u : 0xFFFBBF24u);
        tx += (int)font_width(&UI, s, (int)strlen(s)) + 10;
        cv_fill(&c, (float)tx - 5, TABS_H + 12, 1, BAR_H - 24, C_LINE);
        tx += 3;
    }
    int room = BAR_X + bw - 10 - tx;
    float shift = 0;
    if (g_bar_focus) {
        float cx = font_width(&UI, g_bar, g_bar_caret);
        if (cx > (float)room - 4) shift = cx - (float)room + 4;
        if (g_bar_all && g_bar[0]) cv_fill(&c, (float)tx, TABS_H + 10, fmin2(font_width(&UI, g_bar, (int)strlen(g_bar)), (float)room), BAR_H - 20, 0xFF1D4ED8u);
    }
    Canvas k = c;
    k.x0 = tx;
    k.x1 = tx + room;
    if (g_bar[0]) (void)cv_text(&k, &UI, (float)tx - shift, (float)base, g_bar, (int)strlen(g_bar), C_TEXT);
    else label(&c, &UI, tx, base, room, "Adresse oder Suchbegriff", C_DIM);
    if (g_bar_focus && !g_bar_all) cv_fill(&c, (float)tx + font_width(&UI, g_bar, g_bar_caret) - shift, TABS_H + 11, 1, BAR_H - 22, C_TEXT);
    icon(&c, W - 164, "\xE2\x88\x92", 1);
    icon(&c, W - 132, "+", 1);
    cv_round(&c, (float)W - 94, TABS_H + 11, 13, 13, 6.5f, g_find.open ? C_ACC : C_TEXT); /* magnifier */
    cv_round(&c, (float)W - 92, TABS_H + 13, 9, 9, 4.5f, C_TAB);
    for (int i = 0; i < 6; ++i) cv_fill(&c, (float)(W - 84 + i), (float)(TABS_H + 21 + i), 2, 2, g_find.open ? C_ACC : C_TEXT);
    label(&c, &UIB, W - 66, TABS_H + 26, 28, "JS", g_js_on ? C_ACC : 0xFF4A5C7Eu);
    icon(&c, W - 38, p && mark_find(p->url) >= 0 ? "\xE2\x98\x85" : "\xE2\x98\x86", p && !istarts(p->url, "about:"));

    Canvas v = { g_px + (size_t)top * (size_t)W, W, 0, 0, VW, VH };
    if (p) {
        font_use(css_faces(p->sheet));
        paint_page(&v, p->root, 0, -p->scroll, p->focus, p->caret, (float)VW, (float)VH);
        int a, b, d, e;
        if (g_find.open) {
            need_pieces(p);
            for (int i = 0; i < g_find.n; ++i) mark_range(&v, p, g_find.hit[i].p0, g_find.hit[i].c0, g_find.hit[i].p1, g_find.hit[i].c1, i == g_find.cur ? 0x90FF8C00u : 0x70FFE000u);
        }
        if (selection(p, &a, &b, &d, &e)) mark_range(&v, p, a, b, d, e, 0x603B82F6u);
        float total = p->root->vy1, th = fmax2((float)VH * (float)VH / fmax2(total, 1), 30), ms = max_scroll(p);
        cv_fill(&c, (float)VW, (float)top, SCROLL_W, (float)VH, 0xFFE4E8F0u);
        if (ms > 0) cv_round(&c, (float)VW + 2, (float)top + ((float)VH - th) * p->scroll / ms, SCROLL_W - 4, th, 4, 0xFF8A97B0u);
    } else {
        cv_fill(&c, 0, (float)top, (float)W, (float)VH, 0xFFFFFFFFu);
    }
    if (g_find.open && p) {
        int fx = VW - FIND_W, fy = H - STATUS_H - FIND_H;
        char t[48];
        cv_fill(&c, (float)fx, (float)fy, FIND_W, FIND_H, C_TAB);
        cv_fill(&c, (float)fx, (float)fy, FIND_W, 2, C_ACC);
        cv_round(&c, (float)fx + 8, (float)fy + 7, 220, FIND_H - 13, 4, C_FIELD);
        float cx = font_width(&UI, g_find.text, g_find.caret), sh = cx > 200 ? cx - 200 : 0;
        Canvas k = c;
        k.x0 = fx + 14;
        k.x1 = fx + 224;
        if (g_find.text[0]) (void)cv_text(&k, &UI, (float)fx + 16 - sh, (float)fy + 24, g_find.text, (int)strlen(g_find.text), C_TEXT);
        else label(&c, &UI, fx + 16, fy + 24, 200, "In der Seite suchen", C_DIM);
        if (!g_bar_focus && !p->focus) cv_fill(&k, (float)fx + 16 + cx - sh, (float)fy + 11, 1, 16, C_TEXT);
        if (g_find.n) snprintf(t, sizeof(t), "%d von %d", g_find.cur + 1, g_find.n); else snprintf(t, sizeof(t), "%s", g_find.text[0] ? "nichts" : "");
        label(&c, &UI, fx + 238, fy + 24, 86, t, g_find.n || !g_find.text[0] ? C_DIM : 0xFFFBBF24u);
        label(&c, &UIB, fx + FIND_W - 90, fy + 25, 26, "\xE2\x86\x91", C_TEXT);
        label(&c, &UIB, fx + FIND_W - 60, fy + 25, 26, "\xE2\x86\x93", C_TEXT);
        label(&c, &UIB, fx + FIND_W - 28, fy + 25, 26, "\xC3\x97", C_TEXT);
    }
    if (g_pop.node) {
        cv_fill(&c, (float)g_pop.x, (float)g_pop.y, (float)g_pop.w, (float)(g_pop.rows * 24 + 2), 0xFF3366CCu);
        for (int i = 0; i < g_pop.rows; ++i) {
            Node *o = g_pop.opt[g_pop.first + i];
            Buf l = {0};
            char s[200];
            node_text(o, &l);
            squeeze(s, sizeof(s), l.p ? l.p : "");
            buf_free(&l);
            int sel = o == g_pop.node->picked;
            cv_fill(&c, (float)g_pop.x + 1, (float)(g_pop.y + 1 + i * 24), (float)g_pop.w - 2, 24, sel ? 0xFFDCE8FFu : 0xFFFFFFFFu);
            label(&c, &UI, g_pop.x + 8, g_pop.y + 18 + i * 24, g_pop.w - 14, s, 0xFF202122u);
        }
    }
    cv_fill(&c, 0, (float)(H - STATUS_H), (float)W, STATUS_H, C_BG);
    Style st = UI;
    st.font_px = 12;
    label(&c, &st, 10, H - 6, W - 20, g_hover[0] ? g_hover : g_status[0] ? g_status : "Bereit", C_DIM);
    memcpy(g_win.fb, g_px, (size_t)W * (size_t)H * 4u);
    uwin_flush(&g_win);
    g_dirty = 0;
    g_last_draw = sys_uptime();
}

static void scrolled(Page *p)
{
    if (p->js && js_wants(p->js, "scroll")) (void)script_event(p, p->doc.root, "scroll", "{d:1}");
}

static void viewport(void)
{
    W = g_win.w;
    H = g_win.h;
    VW = W - SCROLL_W;
    VH = H - TABS_H - BAR_H - STATUS_H;
}

/* The window has another size: new picture at once, new layout after a short rest */
static void resized(void)
{
    if (g_win.w == W && g_win.h == H) return;
    uint32_t *n = (uint32_t *)malloc((size_t)g_win.w * (size_t)g_win.h * 4u);
    if (!n) return;
    free(g_px);
    g_px = n;
    viewport();
    g_pop.node = 0;
    g_resize_ms = sys_uptime() | 1u;
    g_dirty = 1;
}

/* Handles input and redraws; also called while the network is busy */
static int pump(void)
{
    WinEvent ev;
    while (uwin_poll(&g_win, &ev) > 0) {
        if (ev.type == EV_CLOSE) { g_running = 0; g_cancel = 1; }
        else if (ev.type == EV_RESIZE) resized();
        else if (ev.type == EV_KEY) { g_gesture = 1; on_key(ev.key & 0xFFu); g_gesture = 0; }
        else if (ev.type == EV_MOUSE && (ev.btn & 1)) { g_gesture = 1; on_click(ev.x, ev.y); g_gesture = 0; }
        else if (ev.type == EV_UP) { g_gesture = 1; on_release(ev.x, ev.y); g_gesture = 0; }
        else if (ev.type == EV_MOVE) { if (g_ptr.down) on_drag(ev.x, ev.y); else on_hover(ev.x, ev.y); }
        else if (ev.type == EV_WHEEL) {
            if (g_pop.node) { g_pop.first += ev.y > 0 ? -3 : 3; if (g_pop.first > g_pop.n - g_pop.rows) g_pop.first = g_pop.n - g_pop.rows; if (g_pop.first < 0) g_pop.first = 0; g_dirty = 1; }
            else if (page()) { scroll_to(page(), page()->scroll - (float)ev.y * 90); scrolled(page()); }
        }
    }
    if (g_resize_ms && sys_uptime() - g_resize_ms > 180) {
        g_resize_ms = 0;
        g_lay_w = VW;
        g_lay_h = VH;
        Page *p = page();
        refresh(p);
        if (p && p->root) scroll_to(p, p->scroll);
        if (p && p->js && js_wants(p->js, "resize")) (void)script_event(p, p->doc.root, "resize", "{d:1}");
        g_dirty = 1;
    }
    if (g_relayout && page() && sys_uptime() - g_last_draw > 150) {
        Page *p = page();
        g_relayout = 0;
        if (p->building) g_relayout = 1;
        else { relayout(p); scroll_to(p, p->scroll); }
    }
    if (g_dirty && g_ntabs && sys_uptime() - g_last_draw >= 30) draw();
    return g_cancel;
}

static void run(int argc, char **argv)
{
    static const int sizes[][2] = { { 1120, 660 }, { 1000, 620 }, { 780, 480 }, { 620, 380 } };
    int ok = -1;
    for (int i = 0; i < 4 && ok != 0; ++i) { W = sizes[i][0]; H = sizes[i][1]; ok = uwin_open(&g_win, "MariniWeb", W, H); }
    if (ok != 0) { printf("browser: Fenster konnte nicht ge\xC3\xB6" "ffnet werden\n"); return; }
    g_px = (uint32_t *)xmalloc((size_t)W * (size_t)H * 4u);
    uwin_resizable(&g_win, 480, 300);
    viewport();
    g_lay_w = VW;
    g_lay_h = VH;
    if (font_init() != 0) { printf("browser: Schriften fehlen\n"); return; }
    UI.font_px = 14;
    UI.color = C_TEXT;
    UIB = UI;
    UIB.font_px = 20;
    g_net_pump = pump;
    marks_load();

    g_ntabs = 1;
    g_tabs[0].cur = -1;
    char u[URL_MAX];
    if (argc > 1 && argv[1] && argv[1][0]) go_typed(argv[1]);
    if (g_nav == NAV_NONE) { url_resolve(u, 0, "about:start"); go(u, 0, 0); g_bar_focus = 1; }

    while (g_running) {
        (void)pump();
        if (g_nav != NAV_NONE) {
            NavKind k = g_nav;
            char *post = g_nav_post;
            char url[URL_MAX];
            strcpy(url, g_nav_url);
            g_nav = NAV_NONE;
            g_nav_post = 0;
            if (g_nav_tab < g_ntabs) load(g_nav_tab, url, post, k, g_nav_step);
            free(post);
            continue;
        }
        if (g_close_tab >= 0) { int i = g_close_tab; g_close_tab = -1; if (i < g_ntabs) close_tab(i); continue; }
        if (g_running && page()) {
            refresh(page()); /* zoom changed while another tab was shown */
            if (run_script()) continue;
            int did = 0;
            if (page()->js) { did = js_poll(page()->js); if (g_js_note[0]) { snprintf(g_status, sizeof(g_status), "%s", g_js_note); g_js_note[0] = '\0'; } refresh(page()); }
            if (g_nav != NAV_NONE) continue;
            if (load_font() || load_image() || did) continue;
        }
        net_close_idle();
        sys_sleep(20);
    }
    for (int i = 0; i < g_ntabs; ++i) page_free(g_tabs[i].page);
    uwin_destroy(&g_win);
}

/* Layout recurses once per nesting level: run on a roomy stack of our own */
int main(int argc, char **argv)
{
#ifdef HOST_BUILD
    run(argc, argv);
#else
    uint64_t a0 = (uint64_t)argc, a1 = (uint64_t)(uintptr_t)argv;
    size_t size = 4u << 20;
    uint8_t *stk = (uint8_t *)malloc(size);
    if (!stk) return 1;
    uint64_t top = ((uint64_t)(uintptr_t)(stk + size)) & ~15ULL;
    __asm__ volatile("movq %%rsp, %%rbx\n\t movq %[top], %%rsp\n\t callq *%[fn]\n\t movq %%rbx, %%rsp"
                     : "+D"(a0), "+S"(a1) : [top] "r"(top), [fn] "r"(run)
                     : "rbx", "rax", "rcx", "rdx", "r8", "r9", "r10", "r11", "memory", "cc",
                       "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7", "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15");
#endif
    return 0;
}
