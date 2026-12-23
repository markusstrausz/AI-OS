#include "web.h"
#include "libc_ext.h"
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "third_party/quickjs/quickjs.h"
#pragma GCC diagnostic pop
#include "prelude_js.h"

/* =========================================================================
 * JavaScript. QuickJS runs the code; prelude.js builds window, document and
 * the DOM classes in JavaScript on top of the small functions in this file.
 * One runtime per page. DOM nodes live in the arena of the page, so a script
 * object can never point to freed memory while the page exists.
 * ========================================================================= */

#define RUN_LIMIT_MS  6000          /* one piece of code may not run longer */
#define MAX_KILLS     3             /* then scripts of the page are switched off */
#define MEM_LIMIT     (96u << 20)
#define DOM_LIMIT     (96u << 20)

typedef struct Net { struct Net *next; int id; char *url, *method, *headers, *body; size_t body_len; int simple; } Net;

struct Js {
    void      *page;
    Doc       *doc;
    JSRuntime *rt;
    JSContext *cx;
    JSValue   *obj;                 /* script object of each node that has one */
    Node     **node;
    uint32_t   n, cap;
    JSValue    api, fire, tick, netdone, proto, wants;
    uint64_t   due;                 /* next timer, 0 = none */
    uint64_t   started;
    int        depth, kills, dead;
    Net       *net;
    Node      *script;              /* running now: document.currentScript */
    char       url[URL_MAX];
};

char g_js_note[160];
static JSClassID g_node_class;

/* --- localStorage: kept until the browser is closed, separate for each origin --- */
typedef struct Item { struct Item *next; char *origin, *key, *value; } Item;
static Item *g_store;
static size_t g_store_bytes;
typedef struct SessionItem { struct SessionItem *next; void *page; char *key, *value; } SessionItem;
static SessionItem *g_session_store;

static void origin_of(const char *url, char *out, size_t cap)
{
    size_t n = 0, slashes = 0;
    while (url[n] && n + 1 < cap) { if (url[n] == '/' && ++slashes == 3) break; out[n] = url[n]; ++n; }
    out[n] = '\0';
}

/* --- Helpers --- */
static Js *self(JSContext *cx) { return (Js *)JS_GetContextOpaque(cx); }

static int timeout(JSRuntime *rt, void *arg)
{
    Js *j = (Js *)arg;
    (void)rt;
    return j->dead || sys_uptime() - j->started > RUN_LIMIT_MS;
}

static void enter(Js *j) { if (j->depth++ == 0) j->started = sys_uptime(); }
static void leave(Js *j)
{
    if (--j->depth) return;
    if (sys_uptime() - j->started > RUN_LIMIT_MS && ++j->kills >= MAX_KILLS) {
        j->dead = 1;
        strcpy(g_js_note, "Die Skripte dieser Seite brauchen zu lange und wurden abgeschaltet");
    } else if (j->doc->a->total > DOM_LIMIT) {
        j->dead = 1;
        strcpy(g_js_note, "Die Skripte dieser Seite brauchen zu viel Speicher und wurden abgeschaltet");
    }
}

static void report(Js *j)
{
    JSValue e = JS_GetException(j->cx);
    const char *s = JS_ToCString(j->cx, e);
    snprintf(g_js_note, sizeof(g_js_note), "Skriptfehler: %s", s ? s : "?");
#ifdef HOST_BUILD
    if (getenv("JSLOG")) {
        JSValue st = JS_GetPropertyStr(j->cx, e, "stack");
        const char *t = JS_ToCString(j->cx, st);
        printf("[js] %s\n%s\n", s ? s : "?", t ? t : "");
        JS_FreeCString(j->cx, t);
        JS_FreeValue(j->cx, st);
    }
#endif
    JS_FreeCString(j->cx, s);
    JS_FreeValue(j->cx, e);
}

static void jobs(Js *j)
{
    JSContext *c;
    for (int i = 0; i < 20000 && !j->dead; ++i) {
        int r = JS_ExecutePendingJob(j->rt, &c);
        if (r == 0) break;
        if (r < 0) report(j);
    }
}

static Node *nd(JSValueConst v) { return (Node *)JS_GetOpaque(v, g_node_class); }

static JSValue wrap(Js *j, Node *n)
{
    JSContext *cx = j->cx;
    if (!n) return JS_NULL;
    if (n->js) return JS_DupValue(cx, j->obj[n->js - 1]);
    if (j->n == j->cap) {
        uint32_t cap = j->cap ? j->cap * 2 : 256;
        JSValue *o = (JSValue *)realloc(j->obj, cap * sizeof(JSValue));
        Node **k = (Node **)realloc(j->node, cap * sizeof(Node *));
        if (o) j->obj = o;
        if (k) j->node = k;
        if (!o || !k) return JS_ThrowOutOfMemory(cx);
        j->cap = cap;
    }
    if (JS_IsUndefined(j->proto)) j->proto = JS_GetPropertyStr(cx, j->api, "proto"); /* while the prelude still runs */
    JSValue a[2] = { n->is_text || !n->name ? JS_NULL : JS_NewString(cx, n->name), JS_NewInt32(cx, n->is_text ? (n->kind == 3 ? 8 : 3) : n->kind == 2 ? 11 : n->in_svg || n->tag == T_svg ? 12 : 1) };
    JSValue proto = JS_Call(cx, j->proto, JS_UNDEFINED, 2, a);
    JS_FreeValue(cx, a[0]);
    if (JS_IsException(proto)) return proto;
    JSValue o = JS_NewObjectProtoClass(cx, proto, g_node_class);
    JS_FreeValue(cx, proto);
    if (JS_IsException(o)) return o;
    JS_SetOpaque(o, n);
    j->obj[j->n] = JS_DupValue(cx, o);
    j->node[j->n] = n;
    n->js = ++j->n;
    return o;
}

static int connected(const Js *j, const Node *n) { while (n->parent) n = n->parent; return n == j->doc->root; }

static int css_part(const Node *n) /* does n hold or belong to a style sheet? */
{
    for (const Node *x = n; x; x = x->parent) if (x->tag == T_style) return 1;
    for (const Node *x = n; x; x = node_next(x, n)) if (x->tag == T_style || (x->tag == T_link && attr(x, "rel") && istr(attr(x, "rel"), "stylesheet"))) return 1;
    return 0;
}

static void changed(Js *j, const Node *n) { if (n && connected(j, n)) host_dirty(j->page, css_part(n)); }

#define FN(name) static JSValue name(JSContext *cx, JSValueConst self_v, int argc, JSValueConst *argv)
#define NODE(v) Js *j = self(cx); Node *n = nd(v); (void)self_v; (void)argc; (void)argv; if (!n) return JS_ThrowTypeError(cx, "not a node")
#define STR(var, i) const char *var = JS_ToCString(cx, argv[i]); if (!var) return JS_EXCEPTION

static Node *skip_text(Node *n, int back) { while (n && n->is_text) n = back ? n->prev : n->next; return n; }

/* walk(node, what) */
FN(f_walk)
{
    NODE(argv[0]);
    int what = 0;
    Node *r = 0;
    JS_ToInt32(cx, &what, argv[1]);
    switch (what) {
        case 0: r = n->parent; break;
        case 1: r = n->first; break;
        case 2: r = n->last; break;
        case 3: r = n->next; break;
        case 4: r = n->prev; break;
        case 5: r = skip_text(n->first, 0); break;
        case 6: r = skip_text(n->last, 1); break;
        case 7: r = skip_text(n->next, 0); break;
        case 8: r = skip_text(n->prev, 1); break;
        case 9: r = n->parent && n->parent->kind == 2 ? 0 : n->parent; break;
        default: break;
    }
    return wrap(j, r);
}

/* kids(node, elements_only) -> array */
FN(f_kids)
{
    NODE(argv[0]);
    int only = JS_ToBool(cx, argv[1]);
    uint32_t i = 0;
    JSValue a = JS_NewArray(cx);
    for (Node *c = n->first; c; c = c->next) if (!only || !c->is_text) JS_SetPropertyUint32(cx, a, i++, wrap(j, c));
    return a;
}

FN(f_name) { NODE(argv[0]); (void)j; return JS_NewString(cx, n->is_text ? (n->kind == 3 ? "#comment" : "#text") : n->name); }

FN(f_doc)
{
    Js *j = self(cx);
    int w = 0;
    (void)self_v; (void)argc;
    JS_ToInt32(cx, &w, argv[0]);
    return wrap(j, w == 0 ? j->doc->root : w == 1 ? j->doc->head : w == 2 ? j->doc->body : w == 3 ? j->script : host_focused(j->page));
}

FN(f_create)
{
    Js *j = self(cx);
    (void)self_v; (void)argc;
    STR(s, 0);
    int kind = 0;
    JS_ToInt32(cx, &kind, argv[1]); /* 0 element, 1 text, 2 fragment, 3 comment, 4 svg element */
    Node *n;
    if (kind == 1 || kind == 3) { n = text_new(j->doc->a, kind == 1 ? s : "", kind == 1 ? strlen(s) : 0); n->kind = (uint8_t)(kind == 3 ? 3 : 0); }
    else {
        n = node_new(j->doc->a, kind == 2 ? "#document-fragment" : s, kind == 4);
        if (kind == 2) n->kind = 2;
    }
    JS_FreeCString(cx, s);
    return wrap(j, n);
}

FN(f_attr) /* attr(node, name [, value|null]) */
{
    NODE(argv[0]);
    STR(k, 1);
    JSValue r = JS_UNDEFINED;
    if (argc < 3) { const char *v = n->is_text ? 0 : attr(n, k); r = v ? JS_NewString(cx, v) : JS_NULL; }
    else if (!n->is_text) {
        const char *v = JS_IsNull(argv[2]) ? 0 : JS_ToCString(cx, argv[2]), *old = attr(n, k);
        if (v ? !old || strcmp(old, v) != 0 : old != 0) {
            int img = n->tag == T_img && (!strcmp(k, "src") || !strcmp(k, "srcset"));
            attr_set(j->doc->a, n, k, v);
            if (img) n->img = 0;
            if (connected(j, n)) host_dirty(j->page, n->tag == T_link || n->tag == T_style);
        }
        JS_FreeCString(cx, v);
    }
    JS_FreeCString(cx, k);
    return r;
}

FN(f_attrs)
{
    NODE(argv[0]);
    (void)j;
    uint32_t i = 0;
    JSValue a = JS_NewArray(cx);
    for (const Attr *x = n->attrs; x; x = x->next) JS_SetPropertyUint32(cx, a, i++, JS_NewString(cx, x->name));
    return a;
}

FN(f_text) /* text(node [, new]) */
{
    NODE(argv[0]);
    if (argc < 2) {
        Buf b = {0};
        if (n->is_text) buf_add(&b, n->text, n->text_len);
        else for (Node *t = n->first; t; t = node_next(t, n)) if (t->is_text) buf_add(&b, t->text, t->text_len);
        JSValue r = JS_NewStringLen(cx, b.p ? b.p : "", b.len);
        buf_free(&b);
        return r;
    }
    size_t len;
    const char *s = JS_ToCStringLen(cx, &len, argv[1]);
    if (!s) return JS_EXCEPTION;
    if (n->is_text) {
        if (n->kind != 3 && (n->text_len != len || memcmp(n->text, s, len))) {
            if (len <= n->text_len) { memcpy((char *)(uintptr_t)n->text, s, len); ((char *)(uintptr_t)n->text)[len] = '\0'; }
            else n->text = ar_strn(j->doc->a, s, len);
            n->text_len = (uint32_t)len;
            changed(j, n);
        }
    } else {
        while (n->first) node_unlink(n->first);
        if (len) node_insert(n, text_new(j->doc->a, s, len), 0);
        changed(j, n);
    }
    JS_FreeCString(cx, s);
    return JS_UNDEFINED;
}

/* Scripts in inserted parts: inline ones run at once, files are fetched by the main loop */
static void run_inserted(Js *j, Node *n)
{
    for (Node *x = n; x; x = node_next(x, n)) {
        x->style = x->before = x->after = 0;    /* may be left over from an older style pass */
        if (x->tag != T_script || x->started || x->in_svg || !connected(j, x)) continue;
        const char *t = attr(x, "type");
        if (attr(x, "src")) { host_dirty(j->page, 2); continue; }
        if (!x->first || (t && *t && !istr(t, "javascript"))) continue;
        x->started = 1;
        Buf b = {0};
        for (Node *k = x->first; k; k = k->next) if (k->is_text) buf_add(&b, k->text, k->text_len);
        if (b.p) (void)js_run(j, b.p, b.len, j->url, 0, x);
        buf_free(&b);
    }
}

FN(f_insert) /* insert(parent, node, before|null) */
{
    NODE(argv[0]);
    Node *c = nd(argv[1]), *before = nd(argv[2]);
    if (!c || n->is_text || c == j->doc->root) return JS_ThrowTypeError(cx, "cannot insert");
    int depth = 0;
    for (Node *p = n; p; p = p->parent) { if (p == c) return JS_ThrowTypeError(cx, "node contains the parent"); if (++depth > DEPTH_MAX) return JS_ThrowRangeError(cx, "tree too deep"); }
    int down = 0, deep = 0;             /* height of the inserted tree */
    for (Node *x = c->first; x; ) {
        if (down + 1 > deep) deep = down + 1;
        if (x->first) { x = x->first; ++down; continue; }
        while (x != c && !x->next) { x = x->parent; --down; }
        if (x == c) break;
        x = x->next;
    }
    if (depth + deep > DEPTH_MAX) return JS_ThrowRangeError(cx, "tree too deep");
    if (before == c) before = c->next;
    if (before && before->parent != n) return JS_ThrowTypeError(cx, "reference node is not a child");
    if (c->parent) changed(j, c);
    if (c->kind == 2) { while (c->first) { Node *x = c->first; node_insert(n, x, before); changed(j, x); run_inserted(j, x); } }
    else { node_insert(n, c, before); changed(j, c); run_inserted(j, c); }
    return JS_UNDEFINED;
}

FN(f_remove)
{
    NODE(argv[0]);
    if (n->parent && n != j->doc->root) {
        changed(j, n);
        Node *f = host_focused(j->page);
        for (Node *x = f; x; x = x->parent) if (x == n) { host_focus(j->page, 0); break; }
        node_unlink(n);
    }
    return JS_UNDEFINED;
}

static Node *copy(Arena *a, const Node *n, int deep, int depth)
{
    if (n->is_text) { Node *t = text_new(a, n->text, n->text_len); t->kind = n->kind; return t; }
    Node *r = node_new(a, n->name, n->in_svg);
    r->kind = n->kind;
    for (const Attr *x = n->attrs; x; x = x->next) attr_set(a, r, x->name, x->value);
    r->checked = n->checked;
    r->started = n->started;
    if (deep && depth < DEPTH_MAX) for (const Node *c = n->first; c; c = c->next) node_insert(r, copy(a, c, 1, depth + 1), 0);
    return r;
}
FN(f_clone) { NODE(argv[0]); return wrap(j, copy(j->doc->a, n, JS_ToBool(cx, argv[1]), 0)); }

FN(f_html) /* html(node, outer) -> text;  html(node, outer, text) */
{
    NODE(argv[0]);
    int outer = JS_ToBool(cx, argv[1]);
    if (argc < 3) {
        Buf b = {0};
        html_serialize(&b, n, outer);
        JSValue r = JS_NewStringLen(cx, b.p ? b.p : "", b.len);
        buf_free(&b);
        return r;
    }
    size_t len;
    const char *s = JS_ToCStringLen(cx, &len, argv[2]);
    if (!s) return JS_EXCEPTION;
    int css = css_part(n);
    Node *f = html_fragment(j->doc->a, s, len, n->in_svg || n->tag == T_svg);
    JS_FreeCString(cx, s);
    Node *into = outer ? n->parent : n, *before = outer ? n->next : 0;
    if (!into) return JS_UNDEFINED;
    if (outer) node_unlink(n); else while (n->first) node_unlink(n->first);
    while (f->first) node_insert(into, f->first, before);
    changed(j, into);
    if (css && connected(j, into)) host_dirty(j->page, 1);
    return JS_UNDEFINED;
}

FN(f_parse) /* parse(text, svg) -> fragment */
{
    Js *j = self(cx);
    size_t len;
    (void)self_v; (void)argc;
    const char *s = JS_ToCStringLen(cx, &len, argv[0]);
    if (!s) return JS_EXCEPTION;
    Node *f = html_fragment(j->doc->a, s, len, JS_ToBool(cx, argv[1]));
    JS_FreeCString(cx, s);
    return wrap(j, f);
}

/* query(root, selector, mode): mode 0 first, 1 all, 2 matches, 3 closest */
FN(f_query)
{
    NODE(argv[0]);
    STR(sel, 1);
    int mode = 0, m;
    uint32_t i = 0;
    JS_ToInt32(cx, &mode, argv[2]);
    JSValue r = mode == 1 ? JS_NewArray(cx) : mode == 2 ? JS_FALSE : JS_NULL;
    Sheet *s = host_sheet(j->page);
    if (mode >= 2) {
        for (Node *x = n; x && x->kind != 2; x = x->parent) {
            m = css_matches(s, x, sel);
            if (m < 0) goto bad;
            if (m) { r = mode == 2 ? JS_TRUE : wrap(j, x); break; }
            if (mode == 2) break;
        }
    } else {
        Node *x = n == j->doc->root && JS_ToBool(cx, argv[3]) ? n : node_next(n, n); /* document.querySelector may return <html> */
        for (; x; x = node_next(x, n)) {
            if (x->is_text) continue;
            m = css_matches(s, x, sel);
            if (m < 0) goto bad;
            if (!m) continue;
            if (!mode) { r = wrap(j, x); break; }
            JS_SetPropertyUint32(cx, r, i++, wrap(j, x));
        }
    }
    JS_FreeCString(cx, sel);
    return r;
bad:
    JS_FreeValue(cx, r);
    r = JS_ThrowSyntaxError(cx, "'%s' is not a valid selector", sel);
    JS_FreeCString(cx, sel);
    return r;
}

FN(f_by_id) /* fast paths: by(root, text, mode): 0 id, 1 class names, 2 tag name */
{
    NODE(argv[0]);
    STR(s, 1);
    int mode = 0;
    uint32_t i = 0, h = hash_n(s, strlen(s)), cls[8];
    int nc = 0;
    JS_ToInt32(cx, &mode, argv[2]);
    JSValue r = mode ? JS_NewArray(cx) : JS_NULL;
    if (mode == 1) for (const char *p = s; *p && nc < 8; ) {
        while (is_ws(*p)) ++p;
        const char *q = p;
        while (*q && !is_ws(*q)) ++q;
        if (q > p) cls[nc++] = hash_n(p, (size_t)(q - p));
        p = q;
    }
    int all = mode == 2 && !strcmp(s, "*");
    if (mode == 2) h = hash_lc(s, strlen(s));
    for (Node *x = node_next(n, n); x; x = node_next(x, n)) {
        if (x->is_text) continue;
        if (mode == 0) { if (x->id_h == h && attr(x, "id") && !strcmp(attr(x, "id"), s)) { r = wrap(j, x); break; } continue; }
        int ok = mode == 2 ? all || x->name_h == h : nc > 0;
        for (int k = 0; mode == 1 && ok && k < nc; ++k) { ok = 0; for (int c = 0; c < x->n_cls && !ok; ++c) ok = x->cls_h[c] == cls[k]; }
        if (ok) JS_SetPropertyUint32(cx, r, i++, wrap(j, x));
    }
    JS_FreeCString(cx, s);
    return r;
}

FN(f_rect)
{
    NODE(argv[0]);
    float r[4];
    int ok = connected(j, n) && host_rect(j->page, n, r);
    JSValue a = JS_NewArray(cx);
    for (uint32_t i = 0; i < 4; ++i) JS_SetPropertyUint32(cx, a, i, JS_NewFloat64(cx, ok ? (double)(int)(r[i] * 100 + (r[i] < 0 ? -0.5f : 0.5f)) / 100 : 0));
    JS_SetPropertyUint32(cx, a, 4, JS_NewBool(cx, ok));
    return a;
}

FN(f_view)
{
    float r[5];
    (void)self_v; (void)argc; (void)argv;
    host_view(self(cx)->page, r);
    JSValue a = JS_NewArray(cx);
    for (uint32_t i = 0; i < 5; ++i) JS_SetPropertyUint32(cx, a, i, JS_NewFloat64(cx, (double)(int)(r[i] + 0.5f)));
    return a;
}

static void color_text(char *o, size_t cap, uint32_t c)
{
    int r = (int)((c >> 16) & 255), g = (int)((c >> 8) & 255), b = (int)(c & 255), a = (int)(c >> 24);
    if (a == 255) snprintf(o, cap, "rgb(%d, %d, %d)", r, g, b);
    else snprintf(o, cap, "rgba(%d, %d, %d, %s%d)", r, g, b, a ? "0." : "", a ? (a * 100 + 127) / 255 : 0);
}
static void px_text(char *o, size_t cap, float v)
{
    int k = (int)(v / g_zoom * 100 + (v < 0 ? -0.5f : 0.5f)), f = k < 0 ? -k : k;
    if (f % 100 == 0) snprintf(o, cap, "%s%dpx", k < 0 ? "-" : "", f / 100);
    else snprintf(o, cap, "%s%d.%02dpx", k < 0 ? "-" : "", f / 100, f % 100);
}
static void len_text(char *o, size_t cap, const Len *l, float base)
{
    if (l->kind == L_AUTO) snprintf(o, cap, "auto");
    else if (l->kind == L_NONE) snprintf(o, cap, "none");
    else px_text(o, cap, l->px + l->pct * base);
}

/* computed(node, property) */
FN(f_computed)
{
    NODE(argv[0]);
    STR(p, 1);
    char t[64] = "";
    static const char *const disp[] = { "none", "block", "inline", "inline-block", "list-item", "table", "inline-table", "table-row-group", "table-row",
        "table-cell", "table-caption", "table-column", "flex", "inline-flex", "grid", "contents" };
    static const char *const side[] = { "top", "right", "bottom", "left" };
    if (connected(j, n)) host_layout(j->page);
    const Style *s = n->is_text ? 0 : n->style;
    float r[4] = { 0, 0, 0, 0 };
    if (!s || !connected(j, n)) goto out;
    for (int i = 0; i < 4; ++i) {
        char k[40];
        snprintf(k, sizeof(k), "margin-%s", side[i]);
        if (!strcmp(p, k)) len_text(t, sizeof(t), &s->m[i], 0);
        snprintf(k, sizeof(k), "padding-%s", side[i]);
        if (!strcmp(p, k)) len_text(t, sizeof(t), &s->p[i], 0);
        snprintf(k, sizeof(k), "border-%s-width", side[i]);
        if (!strcmp(p, k)) px_text(t, sizeof(t), s->bw[i]);
        if (!strcmp(p, side[i])) len_text(t, sizeof(t), &s->inset[i], 0);
    }
    if (t[0]) goto out;
    if (!strcmp(p, "display")) snprintf(t, sizeof(t), "%s", disp[s->display < 16 ? s->display : 1]);
    else if (!strcmp(p, "visibility")) strcpy(t, s->hidden ? "hidden" : "visible");
    else if (!strcmp(p, "color")) color_text(t, sizeof(t), s->color);
    else if (!strcmp(p, "background-color")) color_text(t, sizeof(t), s->bg);
    else if (!strcmp(p, "font-size")) px_text(t, sizeof(t), s->font_px);
    else if (!strcmp(p, "line-height")) px_text(t, sizeof(t), s->line_h < 0 ? -s->line_h * s->font_px : s->line_h);
    else if (!strcmp(p, "font-weight")) snprintf(t, sizeof(t), "%d", s->weight);
    else if (!strcmp(p, "font-style")) strcpy(t, s->italic ? "italic" : "normal");
    else if (!strcmp(p, "position")) strcpy(t, s->sticky ? "sticky" : s->position == POS_RELATIVE ? "relative" : s->position == POS_ABSOLUTE ? "absolute" : s->position == POS_FIXED ? "fixed" : "static");
    else if (!strcmp(p, "float")) strcpy(t, s->flt == FL_LEFT ? "left" : s->flt == FL_RIGHT ? "right" : "none");
    else if (istarts(p, "overflow")) strcpy(t, s->overflow == OV_HIDDEN ? "hidden" : s->overflow == OV_SCROLL ? "auto" : "visible");
    else if (!strcmp(p, "text-align")) strcpy(t, s->align == TA_RIGHT ? "right" : s->align == TA_CENTER ? "center" : s->align == TA_JUSTIFY ? "justify" : "left");
    else if (!strcmp(p, "opacity")) snprintf(t, sizeof(t), s->opacity >= 0.995f ? "1" : "0.%02d", (int)(s->opacity * 100 + 0.5f));
    else if (!strcmp(p, "z-index")) { if (s->has_z) snprintf(t, sizeof(t), "%d", s->z); else strcpy(t, "auto"); }
    else if (!strcmp(p, "box-sizing")) strcpy(t, s->border_box ? "border-box" : "content-box");
    else if (!strcmp(p, "white-space")) strcpy(t, s->ws == WS_NOWRAP ? "nowrap" : s->ws == WS_PRE ? "pre" : s->ws == WS_PRE_WRAP ? "pre-wrap" : "normal");
    else if (!strcmp(p, "transform")) strcpy(t, "none");
    else if (!strcmp(p, "width") || !strcmp(p, "height")) {
        int h = p[0] == 'h';
        if (host_rect(j->page, n, r)) px_text(t, sizeof(t), r[2 + h] * g_zoom - (s->border_box ? 0 : h ? s->p[0].px + s->p[2].px + s->bw[0] + s->bw[2] : s->p[1].px + s->p[3].px + s->bw[1] + s->bw[3]));
        else len_text(t, sizeof(t), h ? &s->h : &s->w, 0);
    } else if (p[0] == '-' && p[1] == '-') {
        uint32_t h = hash_n(p, strlen(p));
        for (const Var *v = s->vars; v; v = v->next) if (v->h == h) { JS_FreeCString(cx, p); return JS_NewString(cx, v->value ? v->value : ""); }
    }
out:
    JS_FreeCString(cx, p);
    return JS_NewString(cx, t);
}

/* state(node, what [, new]): 0 value, 1 checked, 2 chosen option */
FN(f_state)
{
    NODE(argv[0]);
    int w = 0;
    JS_ToInt32(cx, &w, argv[1]);
    if (w == 0) {
        if (argc < 3) return JS_NewString(cx, host_value(n));
        STR(s, 2);
        host_set_value(j->page, n, s);
        JS_FreeCString(cx, s);
    } else if (w == 1) {
        if (argc < 3) return JS_NewBool(cx, n->checked);
        n->checked = (uint8_t)(JS_ToBool(cx, argv[2]) != 0);
        changed(j, n);
    } else {
        if (argc < 3) return wrap(j, n->picked);
        n->picked = nd(argv[2]);
        changed(j, n);
    }
    return JS_UNDEFINED;
}

/* act(what, ...): everything that reaches beyond the document */
FN(f_act)
{
    Js *j = self(cx);
    int what = 0, k = 0;
    double d = 0;
    (void)self_v;
    JS_ToInt32(cx, &what, argv[0]);
    const char *s = argc > 1 && JS_IsString(argv[1]) ? JS_ToCString(cx, argv[1]) : 0;
    if (argc > 1 && !s && !JS_IsObject(argv[1])) (void)JS_ToFloat64(cx, &d, argv[1]);
    if (argc > 2) JS_ToInt32(cx, &k, argv[2]);
    JSValue r = JS_UNDEFINED;
    char u[URL_MAX];
    switch (what) {
        case 0: if (s && !url_resolve(u, j->doc->base, s) && !istarts(u, "data:") && !istarts(u, "about:save") && (k != 3 || host_user_gesture())) host_navigate(j->page, u, k); break;
        case 1: host_history(j->page, (int)d); break;
        case 2: if (s) { /* pushState: only addresses of the same origin */
                if (!url_resolve(u, j->doc->base, s) && (same_origin(u, j->url) || !strcmp(u, j->url))) { host_push(j->page, u, k); snprintf(j->url, sizeof(j->url), "%s", u); }
                else r = JS_ThrowTypeError(cx, "SecurityError: other origin");
            } break;
        case 3: host_scroll(j->page, (float)d); break;
        case 4: if (s) host_title(j->page, s); break;
        case 5: { Node *n = argc > 1 ? nd(argv[1]) : 0; if (!n || connected(j, n)) host_focus(j->page, n); break; }
        case 6: { Node *f = nd(argv[1]), *b = argc > 2 ? nd(argv[2]) : 0; if (f && f->tag == T_form) host_submit(j->page, f, b); break; }
        case 7: if (s) host_message(j->page, s); break;
        case 8: r = JS_NewInt32(cx, host_history_length(j->page)); break;
        case 9: { Buf b = {0}; cookies_get(&b, j->url); r = JS_NewString(cx, b.p ? b.p : ""); buf_free(&b); break; }
        case 10: if (s) cookies_set(j->url, s); break;
        case 11: r = JS_NewBool(cx, s && css_media(host_sheet(j->page), s)); break;
        case 12: r = JS_NewBool(cx, s && css_supports(s)); break;
        case 13: r = JS_NewString(cx, url_resolve(u, argc > 2 && JS_IsString(argv[2]) ? 0 : j->doc->base, s ? s : "") ? "" : u); break;
        case 14: j->due = d < 0 ? 0 : sys_uptime() + (uint64_t)(d > 1e9 ? 1e9 : d) + 1; break;
        case 15: r = JS_NewFloat64(cx, (double)sys_uptime()); break;
        case 16: r = JS_NewString(cx, j->url); break;
        case 17: if (s) { size_t n = strlen(s); (void)sys_clip_set(s, n); } break;
        case 18: r = JS_NewFloat64(cx, (double)(sys_rand() >> 32)); break;
        case 19: if (s) printf("[js] %s\n", s); break;
        default: break;
    }
    JS_FreeCString(cx, s);
    return r;
}

/* resolve(base, ref) -> absolute address or null */
FN(f_resolve)
{
    char u[URL_MAX];
    (void)self_v; (void)argc;
    const char *b = JS_IsString(argv[0]) ? JS_ToCString(cx, argv[0]) : 0;
    STR(s, 1);
    int bad = url_resolve(u, b, s);
    JS_FreeCString(cx, s);
    JS_FreeCString(cx, b);
    return bad ? JS_NULL : JS_NewString(cx, u);
}

static int canvas_hex(char c)
{
    c = (char)lc(c);
    if (is_digit(c)) return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static uint32_t canvas_parse_color(const char *s)
{
    if (!s) return 0xFF000000u;
    if (*s == '#') {
        s++;
        size_t n = strlen(s);
        if (n == 3) {
            uint32_t r = (uint32_t)canvas_hex(s[0]) * 17u;
            uint32_t g = (uint32_t)canvas_hex(s[1]) * 17u;
            uint32_t b = (uint32_t)canvas_hex(s[2]) * 17u;
            return 0xFF000000u | (r << 16) | (g << 8) | b;
        }
        if (n == 6) {
            uint32_t r = (uint32_t)canvas_hex(s[0]) * 16u + canvas_hex(s[1]);
            uint32_t g = (uint32_t)canvas_hex(s[2]) * 16u + canvas_hex(s[3]);
            uint32_t b = (uint32_t)canvas_hex(s[4]) * 16u + canvas_hex(s[5]);
            return 0xFF000000u | (r << 16) | (g << 8) | b;
        }
    }
    if (!strcmp(s, "transparent")) return 0;
    if (!strcmp(s, "white")) return 0xFFFFFFFFu;
    if (!strcmp(s, "red")) return 0xFFFF0000u;
    if (!strcmp(s, "green")) return 0xFF008000u;
    if (!strcmp(s, "blue")) return 0xFF0000FFu;
    if (!strcmp(s, "yellow")) return 0xFFFFFF00u;
    if (!strcmp(s, "black")) return 0xFF000000u;
    return 0xFF000000u;
}

/* canvas(node, op, x, y, w, h, style): 0 clear, 1 fill, 2 stroke */
FN(f_canvas)
{
    Js *j = self(cx);
    (void)self_v;
    if (argc < 3) return JS_UNDEFINED;
    Node *n = nd(argv[0]);
    if (!n || n->tag != T_canvas) return JS_UNDEFINED;
    int op = 0;
    JS_ToInt32(cx, &op, argv[1]);
    double x = 0, y = 0, w = 0, h = 0;
    JS_ToFloat64(cx, &x, argv[2]);
    JS_ToFloat64(cx, &y, argv[3]);
    if (argc > 4) JS_ToFloat64(cx, &w, argv[4]);
    if (argc > 5) JS_ToFloat64(cx, &h, argv[5]);
    const char *style = argc > 6 && JS_IsString(argv[6]) ? JS_ToCString(cx, argv[6]) : 0;
    const char *aw = attr(n, "width"), *ah = attr(n, "height");
    uint32_t cw = aw && is_digit(*aw) ? (uint32_t)atoi(aw) : 300u;
    uint32_t ch = ah && is_digit(*ah) ? (uint32_t)atoi(ah) : 150u;
    if (!n->canvas_px || n->canvas_w != cw || n->canvas_h != ch) {
        free(n->canvas_px);
        if (cw == 0 || ch == 0 || cw > 4096u || ch > 4096u || (size_t)cw * ch > 16u << 20)
            n->canvas_px = 0;
        else
            n->canvas_px = (uint32_t *)calloc((size_t)cw * ch, sizeof(uint32_t));
        n->canvas_w = cw;
        n->canvas_h = ch;
    }
    if (n->canvas_px) {
        int ix = x < 0 ? 0 : (int)x;
        int iy = y < 0 ? 0 : (int)y;
        int iw = (int)w;
        int ih = (int)h;
        if (op == 0) { iw = (int)cw; ih = (int)ch; ix = iy = 0; }
        if (iw < 0) iw = 0;
        if (ih < 0) ih = 0;
        uint32_t color = canvas_parse_color(style);
        for (int py = iy; py < iy + ih && py >= 0 && py < (int)ch; ++py)
            for (int px = ix; px < ix + iw && px >= 0 && px < (int)cw; ++px)
                n->canvas_px[(size_t)py * cw + px] = op == 0 ? 0 : color;
        if (op == 2) {
            int right = ix + iw, bottom = iy + ih;
            for (int px = ix; px < right && px >= 0 && px < (int)cw; ++px) {
                if (iy >= 0 && iy < (int)ch) n->canvas_px[(size_t)iy * cw + px] = color;
                if (bottom - 1 >= 0 && bottom - 1 < (int)ch) n->canvas_px[(size_t)(bottom - 1) * cw + px] = color;
            }
            for (int py = iy; py < bottom && py >= 0 && py < (int)ch; ++py) {
                if (ix >= 0 && ix < (int)cw) n->canvas_px[(size_t)py * cw + ix] = color;
                if (right - 1 >= 0 && right - 1 < (int)cw) n->canvas_px[(size_t)py * cw + right - 1] = color;
            }
        }
        host_dirty(j->page, 0);
    }
    JS_FreeCString(cx, style);
    return JS_UNDEFINED;
}

/* store(op, key, value): 0 get, 1 set, 2 remove, 3 all names, 4 clear */
FN(f_store)
{
    Js *j = self(cx);
    int op = 0;
    JS_ToInt32(cx, &op, argv[0]);
    if (op >= 5) {
        op -= 5;
        const char *k = argc > 1 ? JS_ToCString(cx, argv[1]) : 0;
        const char *v = argc > 2 ? JS_ToCString(cx, argv[2]) : 0;
        JSValue r = op == 3 ? JS_NewArray(cx) : op == 0 ? JS_NULL : JS_UNDEFINED;
        uint32_t i = 0;
        for (SessionItem **at = &g_session_store; *at;) {
            SessionItem *x = *at;
            if (x->page != j->page || (op != 3 && op != 4 && (!k || strcmp(x->key, k)))) { at = &x->next; continue; }
            if (op == 0) { r = JS_NewString(cx, x->value); break; }
            if (op == 3) { JS_SetPropertyUint32(cx, r, i++, JS_NewString(cx, x->key)); at = &x->next; continue; }
            *at = x->next;
            free(x->key); free(x->value); free(x);
            if (op != 4) break;
        }
        if (op == 1 && k && v) {
            SessionItem *x = (SessionItem *)xmalloc(sizeof(SessionItem));
            *x = (SessionItem){ g_session_store, j->page, strdup(k), strdup(v) };
            g_session_store = x;
        }
        JS_FreeCString(cx, k);
        JS_FreeCString(cx, v);
        return r;
    }
    char org[300];
    uint32_t i = 0;
    (void)self_v;
    JS_ToInt32(cx, &op, argv[0]);
    origin_of(j->url, org, sizeof(org));
    const char *k = argc > 1 ? JS_ToCString(cx, argv[1]) : 0, *v = argc > 2 ? JS_ToCString(cx, argv[2]) : 0;
    JSValue r = op == 3 ? JS_NewArray(cx) : op == 0 ? JS_NULL : JS_UNDEFINED;
    for (Item **at = &g_store; *at; ) {
        Item *x = *at;
        if (strcmp(x->origin, org) || (op != 3 && op != 4 && (!k || strcmp(x->key, k)))) { at = &x->next; continue; }
        if (op == 0) { r = JS_NewString(cx, x->value); break; }
        if (op == 3) { JS_SetPropertyUint32(cx, r, i++, JS_NewString(cx, x->key)); at = &x->next; continue; }
        g_store_bytes -= strlen(x->key) + strlen(x->value);
        *at = x->next;
        free(x->origin); free(x->key); free(x->value); free(x);
        if (op != 4) break;
    }
    if (op == 1 && k && v) {
        size_t n = strlen(k) + strlen(v);
        if (g_store_bytes + n > (4u << 20)) r = JS_ThrowRangeError(cx, "QuotaExceededError");
        else {
            Item *x = (Item *)xmalloc(sizeof(Item));
            *x = (Item){ g_store, strdup(org), strdup(k), strdup(v) };
            g_store = x;
            g_store_bytes += n;
        }
    }
    JS_FreeCString(cx, k);
    JS_FreeCString(cx, v);
    return r;
}

/* net(id, method, url, headers, body|null, simple): the answer arrives through netdone */
FN(f_net)
{
    Js *j = self(cx);
    (void)self_v; (void)argc;
    Net *q = (Net *)xmalloc(sizeof(Net)), **at = &j->net;
    memset(q, 0, sizeof(*q));
    JS_ToInt32(cx, &q->id, argv[0]);
    const char *m = JS_ToCString(cx, argv[1]), *u = JS_ToCString(cx, argv[2]), *h = JS_ToCString(cx, argv[3]);
    q->method = strdup(m ? m : "GET");
    q->url = strdup(u ? u : "");
    q->headers = strdup(h ? h : "");
    if (JS_IsString(argv[4])) {
        size_t n;
        const char *b = JS_ToCStringLen(cx, &n, argv[4]);
        if (b) { q->body = (char *)xmalloc(n + 1); memcpy(q->body, b, n); q->body_len = n; }
        JS_FreeCString(cx, b);
    } else if (JS_IsObject(argv[4])) {
        size_t n;
        uint8_t *b = JS_GetArrayBuffer(cx, &n, argv[4]);
        if (b) { q->body = (char *)xmalloc(n + 1); memcpy(q->body, b, n); q->body_len = n; }
        else JS_FreeValue(cx, JS_GetException(cx));
    }
    q->simple = JS_ToBool(cx, argv[5]);
    JS_FreeCString(cx, m);
    JS_FreeCString(cx, u);
    JS_FreeCString(cx, h);
    int n = 0;
    while (*at) { at = &(*at)->next; ++n; }
    if (n > 200) { free(q->method); free(q->url); free(q->headers); free(q->body); free(q); return JS_ThrowRangeError(cx, "too many requests"); }
    *at = q;
    return JS_UNDEFINED;
}

/* bytes -> text as UTF-8, and back */
FN(f_decode)
{
    size_t n;
    (void)self_v; (void)argc;
    uint8_t *b = JS_GetArrayBuffer(cx, &n, argv[0]);
    if (!b) return JS_EXCEPTION;
    return JS_NewStringLen(cx, (const char *)b, n);
}
FN(f_encode)
{
    size_t n;
    (void)self_v; (void)argc;
    const char *s = JS_ToCStringLen(cx, &n, argv[0]);
    if (!s) return JS_EXCEPTION;
    JSValue r = JS_NewArrayBufferCopy(cx, (const uint8_t *)s, n);
    JS_FreeCString(cx, s);
    return r;
}

/* --- ES modules --- */
static char *mod_name(JSContext *cx, const char *base, const char *name, void *arg)
{
    char u[URL_MAX];
    Js *j = (Js *)arg;
    if (!(name[0] == '.' || name[0] == '/' || strstr(name, "://")) || url_resolve(u, base && strstr(base, "://") ? base : j->doc->base, name)) {
        JS_ThrowReferenceError(cx, "module '%s' cannot be found", name);
        return 0;
    }
    return js_strdup(cx, u);
}

static JSModuleDef *mod_load(JSContext *cx, const char *name, void *arg)
{
    Js *j = (Js *)arg;
    Req q = { "GET", 0, 0, 0, 1, 1 };
    Resp r;
    if (url_is_secure(j->url) && !url_is_secure(name)) { JS_ThrowReferenceError(cx, "insecure module '%s'", name); return 0; }
    int st = web_request(&r, name, &q, j->url);
    j->started = sys_uptime(); /* waiting for the network is not the script's fault */
    if (st < 200 || st >= 300 || istr(r.ctype, "html")) { resp_free(&r); JS_ThrowReferenceError(cx, "module '%s' could not be loaded", name); return 0; }
    JSValue f = JS_Eval(cx, r.body, r.len, name, JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
    resp_free(&r);
    if (JS_IsException(f)) return 0;
    JSModuleDef *m = (JSModuleDef *)JS_VALUE_GET_PTR(f);
    JSValue meta = JS_GetImportMeta(cx, m);
    if (!JS_IsException(meta)) { JS_DefinePropertyValueStr(cx, meta, "url", JS_NewString(cx, name), JS_PROP_C_W_E); JS_FreeValue(cx, meta); }
    JS_FreeValue(cx, f);
    return m;
}

/* --- Interface --- */
int js_run(Js *j, const char *src, size_t n, const char *name, int module, Node *script)
{
    if (j->dead) return -1;
    enter(j);
    Node *old = j->script;
    j->script = module ? 0 : script;
    JSValue v;
    if (module) {
        v = JS_Eval(j->cx, src, n, name, JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
        if (!JS_IsException(v)) {
            JSValue meta = JS_GetImportMeta(j->cx, (JSModuleDef *)JS_VALUE_GET_PTR(v));
            if (!JS_IsException(meta)) { JS_DefinePropertyValueStr(j->cx, meta, "url", JS_NewString(j->cx, name), JS_PROP_C_W_E); JS_FreeValue(j->cx, meta); }
            v = JS_EvalFunction(j->cx, v);
        }
    } else v = JS_Eval(j->cx, src, n, name, JS_EVAL_TYPE_GLOBAL);
    int bad = JS_IsException(v);
    if (bad) report(j);
    JS_FreeValue(j->cx, v);
    jobs(j);
    j->script = old;
    leave(j);
    return bad ? -1 : 0;
}

int js_event(Js *j, Node *target, const char *type, const char *init)
{
    if (j->dead) return 0;
    enter(j);
    JSValue a[3] = { wrap(j, target), JS_NewString(j->cx, type), JS_UNDEFINED };
    if (init) { /* our own short notation, never text of a page */
        char t[128];
        snprintf(t, sizeof(t), "(%s)", init);
        a[2] = JS_Eval(j->cx, t, strlen(t), "<event>", JS_EVAL_TYPE_GLOBAL);
    }
    JSValue r = JS_Call(j->cx, j->fire, JS_UNDEFINED, 3, a);
    int no = 0;
    if (JS_IsException(r)) report(j); else no = JS_ToBool(j->cx, r) == 1;
    JS_FreeValue(j->cx, r);
    for (int i = 0; i < 3; ++i) JS_FreeValue(j->cx, a[i]);
    jobs(j);
    leave(j);
    return no;
}

int js_wants(Js *j, const char *type)
{
    if (j->dead) return 0;
    JSValue v = JS_GetPropertyStr(j->cx, j->wants, type);
    int r = JS_ToBool(j->cx, v) == 1;
    JS_FreeValue(j->cx, v);
    return r;
}

int js_code_attr(Js *j, const char *code)
{
    Buf b = {0};
    for (; *code; ++code) {
        if (*code == '%' && code[1] && code[2]) {
            int hi = lc(code[1]), lo = lc(code[2]);
            hi = is_digit(hi) ? hi - '0' : hi - 'a' + 10;
            lo = is_digit(lo) ? lo - '0' : lo - 'a' + 10;
            if (hi >= 0 && hi < 16 && lo >= 0 && lo < 16) { buf_ch(&b, (char)(hi * 16 + lo)); code += 2; continue; }
        }
        buf_ch(&b, *code);
    }
    int r = b.p ? js_run(j, b.p, b.len, "javascript:", 0, 0) : 0;
    buf_free(&b);
    return r;
}

static void net_free(Net *q) { free(q->url); free(q->method); free(q->headers); free(q->body); free(q); }

int js_poll(Js *j)
{
    int did = 0;
    if (j->dead) return 0;
    if (j->due && sys_uptime() >= j->due) {
        j->due = 0;
        enter(j);
        JSValue r = JS_Call(j->cx, j->tick, JS_UNDEFINED, 0, 0);
        if (JS_IsException(r)) report(j);
        JS_FreeValue(j->cx, r);
        jobs(j);
        leave(j);
        did = 1;
    }
    if (j->net) {
        Net *q = j->net;
        j->net = q->next;
        Resp r;
        Req rq = { q->method, q->body, q->body_len, q->headers, q->simple, 1 };
        int st = url_is_secure(j->url) && !url_is_secure(q->url) && !istarts(q->url, "data:") ? -21 : 0;
        memset(&r, 0, sizeof(r));
        if (!st) { ++j->depth; st = web_request(&r, q->url, &rq, j->url); --j->depth; }
        enter(j);
        JSContext *cx = j->cx;
        JSValue a[5] = { JS_NewInt32(cx, q->id), JS_NewInt32(cx, st < 0 ? 0 : st), JS_NewString(cx, r.url), JS_NewStringLen(cx, r.head.p ? r.head.p : "", r.head.len),
                         JS_NewArrayBufferCopy(cx, (const uint8_t *)(r.body ? r.body : ""), r.body ? r.len : 0) };
        JSValue v = JS_Call(cx, j->netdone, JS_UNDEFINED, 5, a);
        if (JS_IsException(v)) report(j);
        JS_FreeValue(cx, v);
        for (int i = 0; i < 5; ++i) JS_FreeValue(cx, a[i]);
        jobs(j);
        leave(j);
        resp_free(&r);
        net_free(q);
        did = 1;
    }
    return did;
}

Js *js_open(void *page, Doc *d, const char *url)
{
    Js *j = (Js *)xmalloc(sizeof(Js));
    memset(j, 0, sizeof(*j));
    j->page = page;
    j->doc = d;
    snprintf(j->url, sizeof(j->url), "%s", url);
    j->rt = JS_NewRuntime();
    if (!j->rt) { free(j); return 0; }
    JS_SetMemoryLimit(j->rt, MEM_LIMIT);
    JS_SetMaxStackSize(j->rt, 1u << 20);
    JS_SetInterruptHandler(j->rt, timeout, j);
    JS_SetModuleLoaderFunc(j->rt, mod_name, mod_load, j);
    j->cx = JS_NewContext(j->rt);
    if (!j->cx) { JS_FreeRuntime(j->rt); free(j); return 0; }
    JS_SetContextOpaque(j->cx, j);
    JS_NewClassID(&g_node_class);
    static const JSClassDef def = { .class_name = "Node" };
    JS_NewClass(j->rt, g_node_class, &def);

    static const struct { const char *name; JSCFunction *f; int n; } fn[] = {
        { "walk", f_walk, 2 }, { "kids", f_kids, 2 }, { "name", f_name, 1 }, { "doc", f_doc, 1 }, { "create", f_create, 2 }, { "attr", f_attr, 2 },
        { "attrs", f_attrs, 1 }, { "text", f_text, 1 }, { "insert", f_insert, 3 }, { "remove", f_remove, 1 }, { "clone", f_clone, 2 }, { "html", f_html, 2 },
        { "parse", f_parse, 2 }, { "query", f_query, 4 }, { "by", f_by_id, 3 }, { "rect", f_rect, 1 }, { "view", f_view, 0 }, { "computed", f_computed, 2 },
        { "state", f_state, 2 }, { "act", f_act, 1 }, { "resolve", f_resolve, 2 }, { "store", f_store, 1 }, { "canvas", f_canvas, 3 }, { "net", f_net, 6 }, { "decode", f_decode, 1 }, { "encode", f_encode, 1 } };
    JSContext *cx = j->cx;
    j->api = JS_NewObject(cx);
    j->fire = j->tick = j->netdone = j->proto = j->wants = JS_UNDEFINED;
    for (size_t i = 0; i < sizeof(fn) / sizeof(fn[0]); ++i) JS_SetPropertyStr(cx, j->api, fn[i].name, JS_NewCFunction(cx, fn[i].f, fn[i].name, fn[i].n));
    enter(j);
    JSValue f = JS_Eval(cx, (const char *)PRELUDE_JS, sizeof(PRELUDE_JS) - 1, "<marini>", JS_EVAL_TYPE_GLOBAL), r = JS_UNDEFINED;
    if (!JS_IsException(f)) r = JS_Call(cx, f, JS_UNDEFINED, 1, &j->api); /* (function (N) { ... }) */
    int bad = JS_IsException(f) || JS_IsException(r);
    if (bad) report(j);
    JS_FreeValue(cx, f);
    JS_FreeValue(cx, r);
    leave(j);
    j->fire = JS_GetPropertyStr(cx, j->api, "fire");
    j->tick = JS_GetPropertyStr(cx, j->api, "tick");
    j->netdone = JS_GetPropertyStr(cx, j->api, "netdone");
    j->wants = JS_GetPropertyStr(cx, j->api, "wants");
    if (bad) { js_close(j); return 0; }
    return j;
}

void js_close(Js *j)
{
    if (!j) return;
    for (uint32_t i = 0; i < j->n; ++i) {
        Node *n = j->node[i];
        n->js = 0;
        if (n->is_text == 0 && n->value && !connected(j, n)) { free(n->value); n->value = 0; }
        JS_FreeValue(j->cx, j->obj[i]);
    }
    free(j->obj);
    free(j->node);
    while (j->net) { Net *q = j->net; j->net = q->next; net_free(q); }
    JS_FreeValue(j->cx, j->api);
    JS_FreeValue(j->cx, j->fire);
    JS_FreeValue(j->cx, j->tick);
    JS_FreeValue(j->cx, j->netdone);
    JS_FreeValue(j->cx, j->proto);
    JS_FreeValue(j->cx, j->wants);
    JS_FreeContext(j->cx);
    JS_FreeRuntime(j->rt);
    free(j);
}
