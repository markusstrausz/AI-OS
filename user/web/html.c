#include "web.h"
#include "entities.h"

static const char *const TAG_NAMES[T_COUNT] = { "",
#define X(t) #t,
TAGS(X)
#undef X
};
static uint32_t g_tag_h[T_COUNT];

static int tag_lookup(uint32_t h)
{
    if (!g_tag_h[1]) for (int i = 1; i < T_COUNT; ++i) g_tag_h[i] = hash_n(TAG_NAMES[i], strlen(TAG_NAMES[i]));
    for (int i = 1; i < T_COUNT; ++i) if (g_tag_h[i] == h) return i;
    return T_NONE;
}

/* --- Character sets --- */
char *to_utf8(const char *s, size_t n, const char *charset, size_t *out_n)
{
    static const uint16_t cp1252[32] = {
        0x20AC, 0x81, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x8D, 0x017D, 0x8F,
        0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x9D, 0x017E, 0x0178
    };
    char cs[32] = "";
    if (n >= 3 && !memcmp(s, "\xEF\xBB\xBF", 3)) { s += 3; n -= 3; strcpy(cs, "utf-8"); }
    if (!cs[0] && charset && charset[0]) snprintf(cs, sizeof(cs), "%s", charset);
    if (!cs[0]) { /* <meta charset> within the first 2 KiB */
        char head[2049];
        size_t hn = n < 2048 ? n : 2048;
        for (size_t i = 0; i < hn; ++i) head[i] = s[i] ? s[i] : ' ';
        head[hn] = '\0';
        for (const char *m = head; (m = istr(m, "<meta")) != 0; m += 5) {
            const char *e = strchr(m, '>'), *c = istr(m, "charset");
            if (!e || !c || c > e) continue;
            c += 7;
            while (*c == ' ' || *c == '=' || *c == '"' || *c == '\'') ++c;
            int k = 0;
            while (k < 31 && (is_alnum(*c) || *c == '-' || *c == '_')) cs[k++] = *c++;
            cs[k] = '\0';
            break;
        }
    }
    int latin = istarts(cs, "iso-8859-1") || ieq(cs, "latin1") || istarts(cs, "windows-125") || ieq(cs, "us-ascii");
    Buf b = {0};
    if (!latin) {
        buf_add(&b, s, n);
    } else {
        for (size_t i = 0; i < n; ++i) {
            uint8_t c = (uint8_t)s[i];
            if (c < 0x80) buf_ch(&b, (char)c);
            else buf_utf8(&b, c < 0xA0 ? cp1252[c - 0x80] : c);
        }
    }
    *out_n = b.len;
    return b.p;
}

/* --- Entities --- */
static const Entity *entity_find(const char *s, size_t n)
{
    int lo = 0, hi = (int)(sizeof(ENTITIES) / sizeof(ENTITIES[0])) - 1;
    while (lo <= hi) {
        int m = (lo + hi) / 2, c = strncmp(ENTITIES[m].name, s, n);
        if (c == 0 && ENTITIES[m].name[n]) c = 1;
        if (c == 0) return &ENTITIES[m];
        if (c < 0) lo = m + 1; else hi = m - 1;
    }
    return 0;
}

/* Appends the decoded entity at p (which points to '&'); returns bytes consumed */
static size_t entity(Buf *b, const char *p, const char *end, int in_attr)
{
    const char *q = p + 1;
    if (q < end && *q == '#') {
        uint32_t v = 0;
        int hex = (q + 1 < end && lc(q[1]) == 'x'), n = 0;
        q += hex ? 2 : 1;
        for (; q < end; ++q, ++n) {
            int c = lc(*q), d = is_digit(c) ? c - '0' : (hex && c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
            if (d < 0) break;
            if (v < 0x200000) v = v * (hex ? 16u : 10u) + (uint32_t)d;
        }
        if (!n) { buf_ch(b, '&'); return 1; }
        if (q < end && *q == ';') ++q;
        if (v >= 0x80 && v < 0xA0) { /* numeric references into windows-1252 */
            char c = (char)v;
            size_t l;
            char *u = to_utf8(&c, 1, "windows-1252", &l);
            buf_add(b, u, l);
            free(u);
        } else {
            buf_utf8(b, v);
        }
        return (size_t)(q - p);
    }
    size_t n = 0;
    while (q + n < end && n < 32 && is_alnum(q[n])) ++n;
    if (q + n < end && q[n] == ';') {
        const Entity *e = entity_find(q, n);
        if (e) { buf_str(b, e->utf8); return n + 2; }
    }
    for (size_t k = n; k >= 2; --k) {
        const Entity *e = entity_find(q, k);
        if (!e || !e->legacy) continue;
        if (in_attr && q + k < end && (q[k] == '=' || is_alnum(q[k]))) break;
        buf_str(b, e->utf8);
        return k + 1;
    }
    buf_ch(b, '&');
    return 1;
}

static int has_byte(const char *s, int c, size_t n)
{
    for (size_t i = 0; i < n; ++i) if (s[i] == (char)c) return 1;
    return 0;
}

static char *decode(Arena *a, const char *s, size_t n, int in_attr, size_t *out_n)
{
    const char *end = s + n;
    if (!has_byte(s, '&', n) && !has_byte(s, '\r', n) && !has_byte(s, '\0', n)) {
        if (out_n) *out_n = n;
        return ar_strn(a, s, n);
    }
    Buf b = {0};
    while (s < end) {
        if (*s == '&') { s += entity(&b, s, end, in_attr); continue; }
        if (*s == '\r') { if (s + 1 >= end || s[1] != '\n') buf_ch(&b, '\n'); ++s; continue; }
        if (*s) buf_ch(&b, *s);
        ++s;
    }
    char *r = ar_strn(a, b.p ? b.p : "", b.len);
    if (out_n) *out_n = b.len;
    buf_free(&b);
    return r;
}

/* --- Tree construction --- */
const char *attr(const Node *n, const char *name)
{
    for (const Attr *a = n->attrs; a; a = a->next) if (!strcmp(a->name, name)) return a->value;
    return 0;
}

Node *node_next(const Node *n, const Node *root)
{
    if (n->first) return n->first;
    while (n && n != root) {
        if (n->next) return n->next;
        n = n->parent;
    }
    return 0;
}

static void append(Node *p, Node *n)
{
    n->parent = p;
    n->prev = p->last;
    if (p->last) p->last->next = n; else p->first = n;
    p->last = n;
}

static void insert_before(Node *ref, Node *n)
{
    n->parent = ref->parent;
    n->next = ref;
    n->prev = ref->prev;
    if (ref->prev) ref->prev->next = n; else ref->parent->first = n;
    ref->prev = n;
}

typedef struct {
    Doc  *d;
    Node *st[DEPTH_MAX + 8];
    int   n;
    int   body_started;
    int   svg;                  /* fragment inside of <svg> */
} Tree;

static Node *top(const Tree *t) { return t->st[t->n - 1]; }

static Node *elem(Arena *a, const char *name, size_t len)
{
    Node *n = (Node *)ar_alloc(a, sizeof(Node));
    char *s = ar_strn(a, name, len);
    for (char *p = s; *p; ++p) *p = (char)lc(*p);
    n->name = s;
    n->name_h = hash_n(s, len);
    n->tag = (uint8_t)tag_lookup(n->name_h);
    return n;
}

static int is_one(int tag, const uint8_t *set) { while (*set) if (*set++ == tag) return 1; return 0; }

static const uint8_t VOID_TAGS[]  = { T_area, T_base, T_br, T_col, T_embed, T_hr, T_img, T_input, T_link, T_meta, T_param, T_source, T_track, T_wbr, T_frame, 0 };
static const uint8_t P_CLOSERS[]  = { T_address, T_article, T_aside, T_blockquote, T_center, T_details, T_dialog, T_dir, T_div, T_dl, T_fieldset,
    T_figcaption, T_figure, T_footer, T_form, T_h1, T_h2, T_h3, T_h4, T_h5, T_h6, T_header, T_hgroup, T_hr, T_main, T_menu, T_nav, T_ol, T_p,
    T_pre, T_section, T_search, T_summary, T_table, T_ul, T_li, T_dt, T_dd, T_xmp, 0 };
static const uint8_t SCOPE[]      = { T_html, T_table, T_td, T_th, T_caption, T_button, T_object, T_marquee, T_template, 0 };
static const uint8_t LI_STOP[]    = { T_ul, T_ol, T_menu, T_dir, T_table, T_td, T_th, T_caption, T_button, T_object, T_template, T_html, 0 };
static const uint8_t DL_STOP[]    = { T_dl, T_table, T_td, T_th, T_caption, T_button, T_object, T_template, T_html, 0 };
static const uint8_t TABLE_STOP[] = { T_table, T_template, T_html, 0 };
static const uint8_t TABLE_CTX[]  = { T_table, T_tbody, T_thead, T_tfoot, T_tr, 0 };
static const uint8_t TABLE_KIDS[] = { T_caption, T_colgroup, T_col, T_thead, T_tbody, T_tfoot, T_tr, T_td, T_th, T_script, T_style, T_template, 0 };
static const uint8_t HEAD_TAGS[]  = { T_title, T_meta, T_link, T_style, T_script, T_base, T_noscript, T_template, 0 };
static const uint8_t HEADINGS[]   = { T_h1, T_h2, T_h3, T_h4, T_h5, T_h6, 0 };

/* Pops up to and including an open tag; gives up at a scope boundary */
static int pop_to(Tree *t, int tag, const uint8_t *stop)
{
    for (int i = t->n - 1; i > 0; --i) {
        if (t->st[i]->tag == tag) { t->n = i; return 1; }
        if (is_one(t->st[i]->tag, stop)) return 0;
    }
    return 0;
}

static void pop_until_in(Tree *t, const uint8_t *set)
{
    while (t->n > 2 && !is_one(top(t)->tag, set)) --t->n;
}

static void push_implied(Tree *t, const char *name)
{
    Node *n = elem(t->d->a, name, strlen(name));
    append(top(t), n);
    if (t->n < DEPTH_MAX) t->st[t->n++] = n;
}

static void start_body(Tree *t)
{
    if (t->body_started) return;
    t->body_started = 1;
    t->n = 1;
    t->st[t->n++] = t->d->body;
}

static void merge_attrs(Node *dst, const Node *src)
{
    for (Attr *a = src->attrs; a; ) {
        Attr *nx = a->next;
        if (!attr(dst, a->name)) { a->next = dst->attrs; dst->attrs = a; }
        a = nx;
    }
}

static void place(Tree *t, Node *n)
{
    Node *p = top(t);
    /* Content that may not live directly in a table goes in front of it */
    if (is_one(p->tag, TABLE_CTX) && !(!n->is_text && is_one(n->tag, TABLE_KIDS)) &&
        !(n->tag == T_form) && !(n->tag == T_input && attr(n, "type") && ieq(attr(n, "type"), "hidden"))) {
        for (int i = t->n - 1; i > 0; --i)
            if (t->st[i]->tag == T_table && t->st[i]->parent) { insert_before(t->st[i], n); return; }
    }
    append(p, n);
}

static void add_text(Tree *t, const char *s, size_t n, int raw)
{
    if (!n) return;
    int blank = 1;
    for (size_t i = 0; i < n && blank; ++i) blank = is_ws(s[i]);
    if (!t->body_started) {
        if (blank) return;
        start_body(t);
    }
    if (blank && is_one(top(t)->tag, TABLE_CTX)) return;
    Node *x = (Node *)ar_alloc(t->d->a, sizeof(Node));
    size_t len;
    x->is_text = 1;
    x->text = raw ? ar_strn(t->d->a, s, n) : decode(t->d->a, s, n, 0, &len);
    x->text_len = (uint32_t)(raw ? n : len);
    if (x->text_len) place(t, x);
}

static void open_tag(Tree *t, Node *n, int self_close)
{
    int g = n->tag;
    if (g == T_html) { merge_attrs(t->d->root, n); return; }
    if (g == T_head) { merge_attrs(t->d->head, n); return; }
    if (g == T_body) { merge_attrs(t->d->body, n); start_body(t); return; }
    if (!t->body_started) {
        if (is_one(g, HEAD_TAGS)) {
            append(t->d->head, n);
            if (!is_one(g, VOID_TAGS)) t->st[t->n++] = n;
            return;
        }
        if (t->n > 1 && (top(t)->tag == T_noscript || top(t)->tag == T_template)) --t->n;
        start_body(t);
    }

    int in_svg = t->svg;
    for (int i = t->n - 1; i > 0 && !in_svg; --i) in_svg = (t->st[i]->tag == T_svg || t->st[i]->tag == T_math);
    if (in_svg) {
        n->in_svg = 1;
        append(top(t), n);
        if (!self_close && t->n < DEPTH_MAX) t->st[t->n++] = n;
        return;
    }

    if (is_one(g, P_CLOSERS)) pop_to(t, T_p, SCOPE);
    if (is_one(g, HEADINGS) && is_one(top(t)->tag, HEADINGS)) --t->n;
    switch (g) {
        case T_li: pop_to(t, T_li, LI_STOP); break;
        case T_dt: case T_dd: if (!pop_to(t, T_dd, DL_STOP)) pop_to(t, T_dt, DL_STOP); break;
        case T_a: pop_to(t, T_a, SCOPE); break;
        case T_button: pop_to(t, T_button, TABLE_STOP); break;
        case T_option: case T_optgroup:
            if (top(t)->tag == T_option) --t->n;
            if (g == T_optgroup && top(t)->tag == T_optgroup) --t->n;
            break;
        case T_caption: case T_colgroup: case T_thead: case T_tbody: case T_tfoot: {
            static const uint8_t s[] = { T_table, T_template, 0 };
            pop_until_in(t, s);
            break;
        }
        case T_tr: {
            static const uint8_t s[] = { T_table, T_tbody, T_thead, T_tfoot, T_template, 0 };
            pop_until_in(t, s);
            if (top(t)->tag == T_table) push_implied(t, "tbody");
            break;
        }
        case T_td: case T_th: {
            static const uint8_t s[] = { T_table, T_tbody, T_thead, T_tfoot, T_tr, T_template, 0 };
            pop_until_in(t, s);
            if (top(t)->tag == T_table) push_implied(t, "tbody");
            if (top(t)->tag != T_tr && top(t)->tag != T_template && t->n > 2) push_implied(t, "tr");
            break;
        }
        default: break;
    }
    place(t, n);
    if (is_one(g, VOID_TAGS)) return;
    if (t->n < DEPTH_MAX) t->st[t->n++] = n;
}

static void close_tag(Tree *t, const char *name, size_t len)
{
    char low[32];
    if (len >= sizeof(low)) len = sizeof(low) - 1;
    for (size_t i = 0; i < len; ++i) low[i] = (char)lc(name[i]);
    uint32_t h = hash_n(low, len);
    int g = tag_lookup(h);
    if (g == T_html || g == T_body) return;
    if (g == T_head) { start_body(t); return; }
    if (g == T_br) { open_tag(t, elem(t->d->a, "br", 2), 0); return; }
    if (g == T_p) {
        for (int i = t->n - 1; i > 0; --i) {
            if (t->st[i]->tag == T_p) { t->n = i; return; }
            if (is_one(t->st[i]->tag, SCOPE)) break;
        }
        if (t->body_started) place(t, elem(t->d->a, "p", 1));
        return;
    }
    int floor = t->body_started ? 2 : 1;
    int heading = is_one(g, HEADINGS);
    int table_part = is_one(g, TABLE_KIDS) || g == T_table;
    for (int i = t->n - 1; i >= floor; --i) {
        Node *n = t->st[i];
        if (n->name_h == h || (heading && is_one(n->tag, HEADINGS))) { t->n = i; return; }
        if (!table_part && (n->tag == T_td || n->tag == T_th || n->tag == T_table || n->tag == T_caption)) return;
        if (table_part && g != T_table && n->tag == T_table) return;
    }
}

static const char *raw_end(const char *p, const char *end, const char *name, size_t n)
{
    for (; p + n + 2 <= end; ++p)
        if (p[0] == '<' && p[1] == '/' && ieqn(p + 2, name, n) && (p + 2 + n == end || !is_alnum(p[2 + n]))) return p;
    return end;
}

static void finish_attrs(Arena *a, Node *n)
{
    n->id_h = 0;
    n->n_cls = 0;
    for (Attr *x = n->attrs; x; x = x->next) {
        if (!strcmp(x->name, "id")) n->id_h = hash_n(x->value, strlen(x->value));
        else if (!strcmp(x->name, "class")) {
            int cnt = 0;
            for (const char *p = x->value; *p; ) {
                while (is_ws(*p)) ++p;
                if (*p) ++cnt;
                while (*p && !is_ws(*p)) ++p;
            }
            if (cnt > 200) cnt = 200;
            n->cls_h = (uint32_t *)ar_alloc(a, (size_t)cnt * 4u + 4u);
            for (const char *p = x->value; *p && n->n_cls < cnt; ) {
                while (is_ws(*p)) ++p;
                const char *s = p;
                while (*p && !is_ws(*p)) ++p;
                if (p > s) n->cls_h[n->n_cls++] = hash_n(s, (size_t)(p - s));
            }
        }
    }
}

static void parse(Doc *d, Arena *a, const char *s, size_t len, int fragment, int svg)
{
    d->a = a;
    d->root = elem(a, "html", 4);
    d->head = elem(a, "head", 4);
    d->body = elem(a, "body", 4);
    append(d->root, d->head);
    append(d->root, d->body);

    Tree *t = (Tree *)ar_alloc(a, sizeof(Tree));
    t->d = d;
    t->st[t->n++] = d->root;
    t->svg = svg;
    if (fragment) start_body(t);

    const char *p = s, *end = s + len, *txt = s;
    while (p < end) {
        if (*p != '<') { ++p; continue; }
        char c = p + 1 < end ? p[1] : 0;
        if (c != '!' && c != '?' && c != '/' && !(lc(c) >= 'a' && lc(c) <= 'z')) { ++p; continue; }
        add_text(t, txt, (size_t)(p - txt), 0);

        if (c == '!' || c == '?') {
            if (end - p >= 4 && p[2] == '-' && p[3] == '-') {
                p += 4;
                if (p < end && *p == '>') { ++p; }
                else {
                    while (p < end && !(end - p >= 3 && p[0] == '-' && p[1] == '-' && p[2] == '>')) ++p;
                    p = p < end ? p + 3 : end;
                }
            } else if (end - p >= 9 && !strncmp(p, "<![CDATA[", 9)) { /* only in SVG */
                const char *q = p += 9;
                while (p < end && !(end - p >= 3 && p[0] == ']' && p[1] == ']' && p[2] == '>')) ++p;
                if (top(t)->in_svg) add_text(t, q, (size_t)(p - q), 1);
                p = p < end ? p + 3 : end;
            } else {
                int depth = 0; /* a DOCTYPE may hold declarations in [ ] */
                while (p < end && (*p != '>' || depth)) { if (*p == '[') ++depth; else if (*p == ']' && depth) --depth; ++p; }
                if (p < end) ++p;
            }
            txt = p;
            continue;
        }

        int closing = (c == '/');
        p += closing ? 2 : 1;
        const char *name = p;
        while (p < end && !is_ws(*p) && *p != '/' && *p != '>') ++p;
        size_t nlen = (size_t)(p - name);
        Node *n = closing ? 0 : elem(a, name, nlen);
        Attr **tail = n ? &n->attrs : 0;
        int self_close = 0;

        while (p < end && *p != '>') {
            if (is_ws(*p)) { ++p; continue; }
            if (*p == '/') { self_close = (p + 1 < end && p[1] == '>'); ++p; continue; }
            const char *an = p++;
            while (p < end && !is_ws(*p) && *p != '=' && *p != '>' && *p != '/') ++p;
            size_t al = (size_t)(p - an);
            const char *q = p;
            while (q < end && is_ws(*q)) ++q;
            const char *v = "";
            size_t vl = 0;
            if (q < end && *q == '=') {
                p = q + 1;
                while (p < end && is_ws(*p)) ++p;
                if (p < end && (*p == '"' || *p == '\'')) {
                    char qc = *p++;
                    v = p;
                    while (p < end && *p != qc) ++p;
                    vl = (size_t)(p - v);
                    if (p < end) ++p;
                } else {
                    v = p;
                    while (p < end && !is_ws(*p) && *p != '>') ++p;
                    vl = (size_t)(p - v);
                }
            }
            if (n) {
                Attr *x = (Attr *)ar_alloc(a, sizeof(Attr));
                char *nm = ar_strn(a, an, al);
                for (char *k = nm; *k; ++k) *k = (char)lc(*k);
                x->name = nm;
                x->value = decode(a, v, vl, 1, 0);
                if (!attr(n, nm)) { *tail = x; tail = &x->next; }
            }
        }
        if (p < end) ++p;
        txt = p;

        if (closing) { close_tag(t, name, nlen); continue; }
        finish_attrs(a, n);
        open_tag(t, n, self_close);

        int g = n->tag;
        if (!n->in_svg && (g == T_script || g == T_style || g == T_textarea || g == T_title || g == T_xmp || g == T_iframe || g == T_noframes)) {
            const char *e = raw_end(p, end, n->name, strlen(n->name));
            if (g == T_textarea && p < e && *p == '\n') ++p;
            if (top(t) == n && p < e) {
                Node *x = (Node *)ar_alloc(a, sizeof(Node));
                size_t l = (size_t)(e - p);
                x->is_text = 1;
                x->text = (g == T_textarea || g == T_title) ? decode(a, p, l, 0, &l) : ar_strn(a, p, l);
                x->text_len = (uint32_t)l;
                append(n, x);
            }
            if (top(t) == n) --t->n;
            p = e;
            while (p < end && *p != '>') ++p;
            if (p < end) ++p;
            txt = p;
        } else if (g == T_pre && p < end && *p == '\n') {
            txt = ++p;
        }
    }
    add_text(t, txt, (size_t)(end - txt), 0);
}

void html_parse(Doc *d, Arena *a, const char *s, size_t len) { parse(d, a, s, len, 0, 0); }

/* --- Changes by scripts --- */
Node *html_fragment(Arena *a, const char *s, size_t len, int svg)
{
    Doc d;
    memset(&d, 0, sizeof(d));
    parse(&d, a, s, len, 1, svg);
    Node *f = d.body;
    f->parent = 0;
    f->tag = T_NONE;
    f->name = "#document-fragment";
    f->name_h = 0;
    f->attrs = 0;
    f->kind = 2;
    for (Node *x = f->first; x; x = node_next(x, f)) if (x->tag == T_script) x->started = 1;
    return f;
}

Node *node_new(Arena *a, const char *name, int svg)
{
    Node *n = elem(a, name, strlen(name));
    n->in_svg = (uint8_t)(svg && n->tag != T_svg);
    return n;
}

Node *text_new(Arena *a, const char *s, size_t n)
{
    Node *x = (Node *)ar_alloc(a, sizeof(Node));
    x->is_text = 1;
    x->text = ar_strn(a, s, n);
    x->text_len = (uint32_t)n;
    return x;
}

void node_unlink(Node *n)
{
    if (!n->parent) return;
    if (n->prev) n->prev->next = n->next; else n->parent->first = n->next;
    if (n->next) n->next->prev = n->prev; else n->parent->last = n->prev;
    n->parent = n->next = n->prev = 0;
}

void node_insert(Node *p, Node *n, Node *before)
{
    node_unlink(n);
    if (before) insert_before(before, n); else append(p, n);
}

/* Overwrites the old text if the new one fits, so that animations do not eat up the arena */
void attr_set(Arena *a, Node *n, const char *name, const char *value)
{
    Attr **at = &n->attrs;
    while (*at && strcmp((*at)->name, name)) at = &(*at)->next;
    if (!value) { if (*at) *at = (*at)->next; }
    else if (*at) {
        size_t l = strlen(value);
        if (l && l <= strlen((*at)->value)) memcpy((char *)(uintptr_t)(*at)->value, value, l + 1);
        else (*at)->value = ar_strn(a, value, l);
    } else {
        Attr *x = (Attr *)ar_alloc(a, sizeof(Attr));
        x->name = ar_str(a, name);
        x->value = ar_str(a, value);
        *at = x;
    }
    if (!strcmp(name, "id") || !strcmp(name, "class")) finish_attrs(a, n);
}

static void escaped(Buf *b, const char *s, size_t n, int in_attr)
{
    for (size_t i = 0; i < n; ++i) {
        char c = s[i];
        if (c == '&') buf_str(b, "&amp;");
        else if (in_attr && c == '"') buf_str(b, "&quot;");
        else if (!in_attr && c == '<') buf_str(b, "&lt;");
        else if (!in_attr && c == '>') buf_str(b, "&gt;");
        else buf_ch(b, c);
    }
}

void html_serialize(Buf *b, const Node *n, int self)
{
    if (n->is_text) {
        int raw = n->parent && (n->parent->tag == T_script || n->parent->tag == T_style);
        if (n->kind == 3) return;
        if (raw) buf_add(b, n->text, n->text_len); else escaped(b, n->text, n->text_len, 0);
        return;
    }
    if (self && n->kind != 2) {
        buf_ch(b, '<');
        buf_str(b, n->name);
        for (const Attr *a = n->attrs; a; a = a->next) { buf_ch(b, ' '); buf_str(b, a->name); buf_str(b, "=\""); escaped(b, a->value, strlen(a->value), 1); buf_ch(b, '"'); }
        buf_ch(b, '>');
        if (is_one(n->tag, VOID_TAGS)) return;
    }
    for (const Node *c = n->first; c; c = c->next) html_serialize(b, c, 1);
    if (self && n->kind != 2) { buf_str(b, "</"); buf_str(b, n->name); buf_ch(b, '>'); }
}
