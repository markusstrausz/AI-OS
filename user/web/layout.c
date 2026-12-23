#include "web.h"

typedef struct { float x0, x1, y0, y1; uint8_t right; } FloatBox;
typedef struct { FloatBox *f; int n, cap; } Bfc;          /* block formatting context: its floats */

typedef enum { I_TEXT, I_SPACE, I_BREAK, I_ATOM, I_OPEN, I_CLOSE, I_FLOAT, I_ABS } ItemType;
typedef struct { uint8_t type, brk, nowrap, keep; Box *box; const char *t; int len; float w; } Item;

static LayoutCtx *L;
static int g_steps;

static void intrinsic(Box *b);
static void layout_box(Box *b, float cbw, float cbh, float fw, float fh, Bfc *bfc, float bx, float by);

int is_control(const Node *n)
{
    return n->tag == T_input || n->tag == T_select || n->tag == T_textarea || n->tag == T_button;
}

/* ===================== Box tree ===================== */

static Box *new_box(BoxKind k, Node *n, const Style *st)
{
    Box *b = (Box *)ar_alloc(L->a, sizeof(Box));
    b->kind = (uint8_t)k;
    b->node = n;
    b->st = st;
    b->min_w = b->max_w = -1;
    b->colspan = b->rowspan = 1;
    return b;
}

static void add_box(Box *p, Box *b)
{
    b->parent = p;
    if (p->last) p->last->next = b; else p->first = b;
    p->last = b;
}

static int out_of_flow(const Box *b) { return b->kind != B_TEXT && b->kind != B_BREAK && (b->st->flt || b->st->position >= POS_ABSOLUTE); }
static int is_abs(const Box *b) { return b->kind != B_TEXT && b->kind != B_BREAK && b->st->position >= POS_ABSOLUTE; }

static int block_level(const Box *b)
{
    return (b->kind == B_BLOCK || b->kind == B_REPLACED) && !b->atom && !out_of_flow(b);
}

static int blank_text(const Box *b)
{
    if (b->kind != B_TEXT || (b->st->ws != WS_NORMAL && b->st->ws != WS_NOWRAP)) return 0;
    for (int i = 0; i < b->len; ++i) if (!is_ws(b->text[i])) return 0;
    return 1;
}

static int is_table_part(int d) { return d == D_ROW_GROUP || d == D_ROW || d == D_CELL || d == D_CAPTION || d == D_COLUMN; }

/* Gives a block container either only block-level or only inline-level children */
static void normalize(Box *b)
{
    int blocks = 0, d = b->st->display;
    int items_only = d == D_FLEX || d == D_INLINE_FLEX || d == D_GRID;
    int table = d == D_TABLE || d == D_INLINE_TABLE || d == D_ROW_GROUP || d == D_ROW;
    for (Box *x = b->first; x; x = x->next) {
        if (block_level(x)) ++blocks;
    }
    if (!blocks && !items_only && !table) { b->inl_ctx = 1; return; }
    Box *list = b->first, *anon = 0;
    b->first = b->last = 0;
    while (list) {
        Box *x = list;
        list = x->next;
        x->next = 0;
        if (block_level(x) || (out_of_flow(x) && !anon) || (items_only && x->kind != B_TEXT && x->kind != B_BREAK)) {
            anon = 0;
            if (items_only && x->kind == B_INLINE && !out_of_flow(x)) { /* blockify */
                x->kind = B_BLOCK;
                normalize(x);
            }
            x->atom = 0;
            add_box(b, x);
            continue;
        }
        if (!anon) {
            if (blank_text(x)) continue;
            anon = new_box(B_BLOCK, b->node, css_anon(L->a, b->st, table ? D_CELL : D_BLOCK));
            anon->inl_ctx = 1;
            add_box(b, anon);
        }
        add_box(anon, x);
    }
}

static const char *roman(int n, int upper)
{
    static const struct { int v; const char *s; } R[] = { { 1000, "m" }, { 900, "cm" }, { 500, "d" }, { 400, "cd" }, { 100, "c" }, { 90, "xc" },
        { 50, "l" }, { 40, "xl" }, { 10, "x" }, { 9, "ix" }, { 5, "v" }, { 4, "iv" }, { 1, "i" } };
    char t[40];
    int k = 0;
    if (n < 1 || n > 3999) n = 1;
    for (int i = 0; i < 13; ++i) while (n >= R[i].v && k < 32) { for (const char *s = R[i].s; *s; ++s) t[k++] = (char)(upper ? *s - 32 : *s); n -= R[i].v; }
    t[k++] = '.';
    return ar_strn(L->a, t, (size_t)k);
}

static void set_marker(Box *b, const Node *n)
{
    int ls = b->st->list_style;
    if (ls == LS_NONE) return;
    if (ls == LS_DISC)   { b->marker = "\xE2\x80\xA2"; return; }
    if (ls == LS_CIRCLE) { b->marker = "\xE2\x97\xA6"; return; }
    if (ls == LS_SQUARE) { b->marker = "\xE2\x96\xAA"; return; }
    int num = 1;
    const Node *list = n->parent;
    const char *v = attr(n, "value");
    if (v) num = atoi(v);
    else {
        const char *s = list ? attr(list, "start") : 0;
        num = s ? atoi(s) : 1;
        for (const Node *x = list ? list->first : 0; x && x != n; x = x->next) {
            if (x->is_text || x->tag != T_li) continue;
            const char *xv = attr(x, "value");
            num = (xv ? atoi(xv) : num) + 1;
        }
    }
    char t[16];
    if (ls == LS_LROMAN || ls == LS_UROMAN) { b->marker = roman(num, ls == LS_UROMAN); return; }
    if ((ls == LS_LALPHA || ls == LS_UALPHA) && num >= 1) {
        char r[8];
        int k = 0, i = 0;
        while (num > 0 && k < 6) { --num; r[k++] = (char)((ls == LS_LALPHA ? 'a' : 'A') + num % 26); num /= 26; }
        while (k > 0) t[i++] = r[--k];
        t[i++] = '.';
        t[i] = '\0';
    } else snprintf(t, sizeof(t), "%d.", num);
    b->marker = ar_str(L->a, t);
}

static int replaced(const Node *n)
{
    int g = n->tag;
    return g == T_img || g == T_svg || g == T_video || g == T_iframe || g == T_canvas || g == T_embed || g == T_audio ||
           (g == T_object && !n->first) || g == T_input || g == T_select || g == T_textarea;
}

static void build_children(Box *b, Node *n);

static void add_pseudo(Box *b, Node *n, const Style *st)
{
    int d = st->display;
    Box *x = new_box(d == D_INLINE ? B_INLINE : B_BLOCK, n, st);
    x->atom = (d == D_INLINE_BLOCK || d == D_INLINE_FLEX || d == D_INLINE_TABLE);
    if (st->content[0]) {
        Box *t = new_box(B_TEXT, n, st);
        t->text = st->content;
        t->len = (int)strlen(st->content);
        add_box(x, t);
    }
    if (x->kind == B_BLOCK) x->inl_ctx = 1;
    add_box(b, x);
}

static void build(Box *p, Node *n)
{
    if (n->is_text) {
        Box *b = new_box(B_TEXT, n, p->st);
        b->text = n->text;
        b->len = (int)n->text_len;
        add_box(p, b);
        return;
    }
    const Style *st = n->style;
    int d = st->display;
    if (d == D_NONE || d == D_COLUMN || n->in_svg) return;
    if (n->tag == T_br) { add_box(p, new_box(B_BREAK, n, p->st)); return; }
    if (n->tag == T_wbr) {
        Box *b = new_box(B_TEXT, n, p->st);
        b->text = "\xE2\x80\x8B";
        b->len = 3;
        add_box(p, b);
        return;
    }
    if (d == D_CONTENTS && !replaced(n)) { build_children(p, n); return; }

    int rep = replaced(n);
    Box *b = new_box(rep ? B_REPLACED : d == D_INLINE ? B_INLINE : B_BLOCK, n, st);
    b->atom = (d == D_INLINE_BLOCK || d == D_INLINE_FLEX || d == D_INLINE_TABLE || (rep && d == D_INLINE)) && !out_of_flow(b);
    if (is_table_part(d) && !rep) { /* a stray table part outside of a table behaves like a block */
        int pd = p->st->display;
        int ok = d == D_CELL ? (pd == D_ROW || pd == D_ROW_GROUP || pd == D_TABLE || pd == D_INLINE_TABLE)
               : d == D_ROW ? (pd == D_ROW_GROUP || pd == D_TABLE || pd == D_INLINE_TABLE) : (pd == D_TABLE || pd == D_INLINE_TABLE);
        if (!ok) {
            Style *s = (Style *)ar_alloc(L->a, sizeof(Style));
            *s = *st;
            s->display = d == D_CELL ? D_INLINE_BLOCK : D_BLOCK;
            b->st = st = s;
            b->atom = d == D_CELL && !out_of_flow(b);
        }
    }
    if (n->tag == T_td || n->tag == T_th) {
        const char *v = attr(n, "colspan");
        if (v) b->colspan = atoi(v);
        if (b->colspan < 1 || b->colspan > 200) b->colspan = 1;
        v = attr(n, "rowspan");
        if (v) { b->rowspan = atoi(v); if (b->rowspan == 0) b->rowspan = 1000; }
        if (b->rowspan < 1 || b->rowspan > 1000) b->rowspan = 1;
    }
    add_box(p, b);
    if (rep) return;
    if (d == D_LIST_ITEM) set_marker(b, n);
    build_children(b, n);

    if (b->kind == B_INLINE) {
        int blk = 0;
        for (Box *x = b->first; x && !blk; x = x->next) blk = block_level(x);
        if (!blk) return;
        b->kind = B_BLOCK; /* block inside inline: treat the wrapper as a block */
        b->atom = 0;
    }
    normalize(b);
}

static void build_children(Box *b, Node *n)
{
    if (n->before && !(n->tag == T_summary && n->style->list_style == LS_NONE)) add_pseudo(b, n, n->before);
    for (Node *x = n->first; x; x = x->next) build(b, x);
    if (n->after) add_pseudo(b, n, n->after);
}

/* ===================== Sizes ===================== */

static float res(const Len *l, float base) { return l->px + l->pct * (base > 0 ? base : 0); }
static int definite(const Len *l, float base) { return l->kind == L_LEN && (l->pct == 0 || base >= 0); }

static float edge_w(const Box *b) { return b->p[1] + b->p[3] + b->st->bw[1] + b->st->bw[3]; }
static float edge_h(const Box *b) { return b->p[0] + b->p[2] + b->st->bw[0] + b->st->bw[2]; }

static void edges(Box *b, float cbw)
{
    for (int i = 0; i < 4; ++i) {
        b->p[i] = fmax2(res(&b->st->p[i], cbw), 0);
        b->m[i] = b->st->m[i].kind == L_LEN ? res(&b->st->m[i], cbw) : 0;
    }
}

static int is_bfc(const Box *b)
{
    int d = b->st->display;
    return b->atom || b->st->flt || b->st->position >= POS_ABSOLUTE || b->st->overflow || b->kind == B_REPLACED || !b->parent ||
           !(d == D_BLOCK || d == D_LIST_ITEM || d == D_INLINE);
}

static float min_width(const Box *b, float cbw)
{
    const Len *l = &b->st->min_w;
    if (l->kind != L_LEN) return 0;
    return res(l, cbw) + (b->st->border_box ? 0 : edge_w(b));
}

static float clamp_w(const Box *b, float w, float cbw)
{
    const Len *l = &b->st->max_w;
    if (definite(l, cbw)) w = fmin2(w, res(l, cbw) + (b->st->border_box ? 0 : edge_w(b)));
    return fmax2(fmax2(w, min_width(b, cbw)), edge_w(b));
}

/* Border-box width from CSS, or -1 for auto */
static float css_width(Box *b, float cbw)
{
    const Len *l = &b->st->w;
    if (l->kind == L_MIN || l->kind == L_MAX || l->kind == L_FIT) {
        intrinsic(b);
        float mm = b->m[1] + b->m[3];
        return l->kind == L_MIN ? b->min_w - mm : l->kind == L_MAX ? b->max_w - mm : fmin2(fmax2(b->min_w, cbw), b->max_w) - mm;
    }
    if (!definite(l, cbw)) return -1;
    return res(l, cbw) + (b->st->border_box ? 0 : edge_w(b));
}

static float css_height(const Box *b, float cbh)
{
    const Len *l = &b->st->h;
    if (!definite(l, cbh)) return -1;
    return res(l, cbh) + (b->st->border_box ? 0 : edge_h(b));
}

static float shrink_to_fit(Box *b, float avail) /* border box */
{
    intrinsic(b);
    float mm = b->m[1] + b->m[3];
    return fmin2(fmax2(b->min_w, avail), b->max_w) - mm;
}

/* Content size of images, controls and other replaced elements */
static void replaced_size(Box *b, float cbw, float cbh, float *ow, float *oh)
{
    const Node *n = b->node;
    const Style *st = b->st;
    float w = -1, h = -1, nw = 0, nh = 0, ratio = 0, x;
    x = css_width(b, cbw);
    if (st->w.kind == L_LEN && x >= 0) w = fmax2(x - edge_w(b), 0);
    x = css_height(b, cbh);
    if (x >= 0) h = fmax2(x - edge_h(b), 0);
    if (n->img && n->img->state == 1 && n->tag != T_svg) { nw = (float)n->img->w * g_zoom; nh = (float)n->img->h * g_zoom; }
    else if (n->tag == T_img || n->tag == T_svg || n->tag == T_video || n->tag == T_iframe || n->tag == T_canvas) {
        const char *aw = attr(n, "width"), *ah = attr(n, "height");
        if (aw && ah && is_digit(*aw) && is_digit(*ah)) { nw = (float)atoi(aw) * g_zoom; nh = (float)atoi(ah) * g_zoom; }
        else if (n->tag == T_svg) {
            const char *vb = attr(n, "viewbox");
            nw = nh = 24;
            if (vb) {
                double v[4] = {0};
                for (int i = 0; i < 4 && *vb; ++i) { while (is_ws(*vb) || *vb == ',') ++vb; v[i] = num_parse(&vb); }
                if (v[2] > 0 && v[3] > 0) { nw = (float)v[2] * g_zoom; nh = (float)v[3] * g_zoom; }
            }
        } else if (n->tag != T_img) { nw = 300 * g_zoom; nh = 150 * g_zoom; }
        else if (w < 0 && h < 0) { /* not loaded: room for the alt text */
            const char *alt = attr(n, "alt");
            if (alt && *alt) { nw = fmin2(font_width(st, alt, (int)strlen(alt)) + 8, 300); nh = st->font_px * 1.4f; }
        }
    } else if (n->tag == T_audio) { nw = 260 * g_zoom; nh = 32 * g_zoom; }
    else if (n->tag == T_input || n->tag == T_textarea || n->tag == T_select) {
        const char *type = attr(n, "type"), *v;
        float em = font_width(st, "0", 1), lh = st->font_px * 1.25f;
        nh = lh;
        if (n->tag == T_textarea) {
            nw = (float)((v = attr(n, "cols")) != 0 && atoi(v) > 0 ? atoi(v) : 20) * em;
            nh = (float)((v = attr(n, "rows")) != 0 && atoi(v) > 0 ? atoi(v) : 2) * lh;
        } else if (n->tag == T_select) {
            for (const Node *o = n->first; o; o = node_next(o, n))
                if (o->is_text) { const char *s = o->text; int k = (int)o->text_len; while (k && is_ws(*s)) { ++s; --k; } while (k && is_ws(s[k - 1])) --k; nw = fmax2(nw, font_width(st, s, k)); }
            nw = fmin2(nw + 4, 400);
        } else if (type && (ieq(type, "submit") || ieq(type, "button") || ieq(type, "reset"))) {
            v = attr(n, "value");
            if (!v) v = ieq(type, "submit") ? "Absenden" : ieq(type, "reset") ? "Zur\xC3\xBC" "cksetzen" : "";
            nw = font_width(st, v, (int)strlen(v));
        } else if (type && (ieq(type, "checkbox") || ieq(type, "radio"))) {
            nw = nh = 13 * g_zoom;
        } else {
            nw = (float)((v = attr(n, "size")) != 0 && atoi(v) > 0 ? atoi(v) : 20) * em;
        }
    }
    if (nw > 0 && nh > 0 && !(n->tag == T_input || n->tag == T_textarea || n->tag == T_select)) ratio = nw / nh;
    if (st->aspect > 0 && !(n->img && n->img->state == 1 && w >= 0 && h >= 0)) ratio = st->aspect;
    if (w < 0 && h < 0) { w = nw; h = ratio > 0 ? w / ratio : nh; }
    else if (w < 0) w = ratio > 0 ? h * ratio : nw;
    else if (h < 0) h = ratio > 0 ? w / ratio : nh;

    float ew = st->border_box ? edge_w(b) : 0, eh = st->border_box ? edge_h(b) : 0;
    int auto_h = st->h.kind != L_LEN;
    if (definite(&st->max_w, cbw)) { float m = fmax2(res(&st->max_w, cbw) - ew, 0); if (w > m) { w = m; if (auto_h && ratio > 0) h = w / ratio; } }
    if (st->min_w.kind == L_LEN)   { float m = res(&st->min_w, cbw) - ew; if (w < m) { w = m; if (auto_h && ratio > 0) h = w / ratio; } }
    if (definite(&st->max_h, cbh)) { float m = fmax2(res(&st->max_h, cbh) - eh, 0); if (h > m) { h = m; if (st->w.kind != L_LEN && ratio > 0) w = h * ratio; } }
    if (definite(&st->min_h, cbh)) { float m = res(&st->min_h, cbh) - eh; if (h < m) h = m; }
    *ow = w;
    *oh = h;
}

/* ===================== Inline items ===================== */

typedef struct { Item *v; int n, cap; int space; } Items;

static Item *push(Items *s, int type, Box *b)
{
    if (s->n == s->cap) {
        int cap = s->cap ? s->cap * 2 : 32;
        Item *v = (Item *)ar_alloc(L->a, (size_t)cap * sizeof(Item));
        if (s->n) memcpy(v, s->v, (size_t)s->n * sizeof(Item));
        s->v = v;
        s->cap = cap;
    }
    Item *it = &s->v[s->n++];
    memset(it, 0, sizeof(*it));
    it->type = (uint8_t)type;
    it->box = b;
    return it;
}

static int cjk(uint32_t c) { return (c >= 0x2E80 && c <= 0x9FFF) || (c >= 0xAC00 && c <= 0xD7AF) || (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFF00 && c <= 0xFFEF); }

static const char *transformed(const Box *b, int *len)
{
    int tr = b->st->transform;
    if (!tr) return b->text;
    Buf o = {0};
    const char *p = b->text, *e = p + b->len;
    int start = 1;
    while (p < e) {
        const char *q = p;
        uint32_t c = utf8_next(&p, e);
        int up = tr == TR_UPPER || (tr == TR_CAPITAL && start), low = tr == TR_LOWER;
        start = c < 128 && !is_alnum((int)c) && c != '\'';
        if (up && c == 0xDF) { buf_str(&o, "SS"); continue; }
        if (up && ((c >= 'a' && c <= 'z') || (c >= 0xE0 && c <= 0xFE && c != 0xF7) || (c >= 0x3B1 && c <= 0x3C9 && c != 0x3C2) || (c >= 0x430 && c <= 0x44F))) buf_utf8(&o, c - 32);
        else if (up && c >= 0x100 && c < 0x137 && (c & 1)) buf_utf8(&o, c - 1);
        else if (low && ((c >= 'A' && c <= 'Z') || (c >= 0xC0 && c <= 0xDE && c != 0xD7) || (c >= 0x391 && c <= 0x3A9) || (c >= 0x410 && c <= 0x42F))) buf_utf8(&o, c + 32);
        else buf_add(&o, q, (size_t)(p - q));
    }
    *len = (int)o.len;
    const char *r = ar_strn(L->a, o.p ? o.p : "", o.len);
    buf_free(&o);
    return r;
}

static void text_items(Items *s, Box *b)
{
    int len = b->len, ws = b->st->ws;
    const char *p = transformed(b, &len), *e = p + len;
    int pre = ws == WS_PRE || ws == WS_PRE_WRAP, nl = pre || ws == WS_PRE_LINE, nowrap = ws == WS_NOWRAP || ws == WS_PRE;
    float sp = font_width(b->st, " ", 1);
    while (p < e) {
        if (is_ws(*p)) {
            if (nl && *p == '\n') { push(s, I_BREAK, b); s->space = 1; ++p; continue; }
            if (pre) {
                int k = 0;
                while (p < e && is_ws(*p) && *p != '\n') { k += *p == '\t' ? 8 : 1; ++p; }
                Item *it = push(s, I_SPACE, b);
                it->w = sp * (float)k;
                it->keep = 1;
                it->nowrap = (uint8_t)nowrap;
                s->space = 0;
                continue;
            }
            while (p < e && is_ws(*p) && !(nl && *p == '\n')) ++p;
            if (s->space) continue;
            Item *it = push(s, I_SPACE, b);
            it->w = sp;
            it->nowrap = (uint8_t)nowrap;
            s->space = 1;
            continue;
        }
        const char *w = p;
        int brk = 0;
        while (p < e && !is_ws(*p) && !brk) {
            if ((uint8_t)*p < 0x80) {
                char c = *p++;
                if (c == '-' && p - w > 1 && p < e && is_alnum((uint8_t)*p) && !is_digit((uint8_t)*p)) brk = 1;
                else if ((c == '/' || c == '?') && p - w > 12) brk = 1;
            } else {
                const char *q = p;
                uint32_t c = utf8_next(&p, e);
                if (c == 0x200B || c == 0xAD) brk = 1;
                else if (c == 0x2013 || c == 0x2014) brk = p - w > 3;
                else if (cjk(c)) { if (q > w) { p = q; } brk = 1; }
            }
        }
        Item *it = push(s, I_TEXT, b);
        it->t = w;
        it->len = (int)(p - w);
        it->w = font_width(b->st, w, it->len);
        it->brk = (uint8_t)brk;
        it->nowrap = (uint8_t)nowrap;
        s->space = 0;
    }
}

static void collect(Items *s, Box *p)
{
    for (Box *b = p->first; b; b = b->next) {
        if (b->kind == B_TEXT) { text_items(s, b); continue; }
        if (b->kind == B_BREAK) { push(s, I_BREAK, b); s->space = 1; continue; }
        if (is_abs(b)) { push(s, I_ABS, b); continue; }
        if (b->st->flt) { push(s, I_FLOAT, b); continue; }
        if (b->kind == B_INLINE) {
            for (int i = 0; i < 4; ++i) { b->p[i] = b->st->p[i].px; b->m[i] = b->st->m[i].kind == L_LEN ? b->st->m[i].px : 0; }
            push(s, I_OPEN, b)->w = b->m[3] + b->st->bw[3] + b->p[3];
            collect(s, b);
            push(s, I_CLOSE, b)->w = b->m[1] + b->st->bw[1] + b->p[1];
            continue;
        }
        Item *it = push(s, I_ATOM, b);
        it->nowrap = p->st->ws == WS_NOWRAP || p->st->ws == WS_PRE;
        s->space = 0;
    }
}

static void items_of(Box *b)
{
    if (b->items) return;
    Items s = {0};
    s.space = 1;
    collect(&s, b);
    if (!s.v) push(&s, I_ABS, 0), s.n = 0;
    b->items = s.v;
    b->n_items = s.n;
}

/* ===================== Intrinsic widths ===================== */

typedef struct TCell { Box *b; int r, c, rs, cs; } TCell;
typedef struct {
    int     ncol, nrow, ncell;
    TCell  *cell;
    Box   **row;
    float  *cmin, *cmax, *cpct, *cfix;
    float   sx, sy;
} Table;

static Table *table_info(Box *b);

static void intrinsic(Box *b)
{
    if (b->max_w >= 0) return;
    const Style *st = b->st;
    float mn = 0, mx = 0;
    edges(b, 0);
    if (b->kind == B_REPLACED) {
        float w, h;
        replaced_size(b, -1, -1, &w, &h);
        mx = w;
        mn = (st->w.kind == L_LEN && st->w.pct > 0) || st->max_w.pct > 0 ? 0 : w;
    } else if (b->inl_ctx) {
        items_of(b);
        float line = 0, chunk = 0, floats = 0;
        for (int i = 0; i < b->n_items; ++i) {
            const Item *it = &((Item *)b->items)[i];
            float w = it->w;
            if (it->type == I_ABS) continue;
            if (it->type == I_FLOAT) { intrinsic(it->box); floats += it->box->max_w; mn = fmax2(mn, it->box->min_w); continue; }
            if (it->type == I_BREAK) { mx = fmax2(mx, line); mn = fmax2(mn, chunk); line = chunk = 0; continue; }
            if (it->type == I_SPACE) {
                line += w;
                if (it->nowrap) chunk += w; else { mn = fmax2(mn, chunk); chunk = 0; }
                if (i + 1 == b->n_items && !it->keep) line -= w;
                continue;
            }
            if (it->type == I_ATOM) {
                intrinsic(it->box);
                line += it->box->max_w;
                if (it->nowrap) chunk += it->box->min_w;
                else { mn = fmax2(mn, fmax2(chunk, it->box->min_w)); chunk = 0; }
                continue;
            }
            line += w;
            chunk += w;
            if (it->type == I_TEXT && it->brk && !it->nowrap) { mn = fmax2(mn, chunk); chunk = 0; }
            if (it->type == I_TEXT && it->box->st->wrap_any && !it->nowrap) chunk = fmin2(chunk, it->box->st->font_px * 2);
        }
        mx = fmax2(mx, line) + floats;
        mn = fmax2(mn, chunk);
        if (st->indent > 0) mx += st->indent;
    } else if (st->display == D_TABLE || st->display == D_INLINE_TABLE) {
        Table *t = table_info(b);
        mn = mx = t->sx * (float)(t->ncol + 1);
        for (int i = 0; i < t->ncol; ++i) { mn += t->cmin[i]; mx += t->cmax[i]; }
        for (Box *x = b->first; x; x = x->next) if (x->st->display == D_CAPTION) { intrinsic(x); mn = fmax2(mn, x->min_w); }
        if (mx < mn) mx = mn;
    } else if ((st->display == D_FLEX || st->display == D_INLINE_FLEX) && !(st->fdir & 1)) {
        int n = 0;
        for (Box *x = b->first; x; x = x->next) {
            if (is_abs(x)) continue;
            intrinsic(x);
            float base = x->max_w;
            if (x->st->basis.kind == L_LEN && x->st->basis.pct == 0 && x->st->basis.px > 0) base = fmax2(x->st->basis.px, x->min_w);
            mx += base;
            mn = st->fwrap ? fmax2(mn, x->min_w) : mn + x->min_w;
            ++n;
        }
        if (n > 1) { mx += st->gap_x * (float)(n - 1); if (!st->fwrap) mn += st->gap_x * (float)(n - 1); }
    } else {
        float fl = 0, kid = 0;
        for (Box *x = b->first; x; x = x->next) {
            if (is_abs(x)) continue;
            intrinsic(x);
            mn = fmax2(mn, x->min_w);
            if (x->st->flt) { fl += x->max_w; mx = fmax2(mx, fl); }
            else { if (x->st->clear) fl = 0; kid = fmax2(kid, x->max_w); mx = fmax2(mx, x->max_w); }
        }
        if (st->display == D_GRID && st->cols && !st->cols->repeat_min) {
            float fixed = 0;
            int loose = 0;
            for (int i = 0; i < st->cols->n; ++i) if (st->cols->t[i].kind == 0) fixed += st->cols->t[i].v; else ++loose;
            fixed += st->gap_x * (float)(st->cols->n - 1);
            mx = fmax2(fixed + kid * (float)(loose ? loose : 0), 0);
            mn = fmax2(mn, fixed);
        }
    }
    float e = edge_w(b), mm = b->m[1] + b->m[3];
    if (b->kind != B_REPLACED) {
        if (st->w.kind == L_LEN && st->w.pct == 0) {
            float w = st->w.px - (st->border_box ? e : 0);
            if (w < 0) w = 0;
            if (st->display == D_TABLE || st->display == D_INLINE_TABLE) { mx = fmax2(mn, w); if (w > mn) mn = w; }
            else mn = mx = w;
        }
        if (st->max_w.kind == L_LEN && st->max_w.pct == 0) { float w = fmax2(st->max_w.px - (st->border_box ? e : 0), 0); mn = fmin2(mn, w); mx = fmin2(mx, w); }
        if (st->min_w.kind == L_LEN && st->min_w.pct == 0) { float w = st->min_w.px - (st->border_box ? e : 0); mn = fmax2(mn, w); mx = fmax2(mx, w); }
    }
    b->min_w = mn + e + mm;
    b->max_w = fmax2(mx, mn) + e + mm + 0.01f;
}

/* ===================== Floats ===================== */

static void band(const Bfc *f, float y, float h, float x0, float x1, float *l, float *r)
{
    *l = x0;
    *r = x1;
    if (h < 1) h = 1;
    for (int i = 0; i < f->n; ++i) {
        const FloatBox *b = &f->f[i];
        if (b->y1 <= y || b->y0 >= y + h || b->y1 <= b->y0) continue;
        if (b->right) { if (b->x0 < *r) *r = b->x0; } else if (b->x1 > *l) *l = b->x1;
    }
}

static float next_float_end(const Bfc *f, float y)
{
    float best = -1;
    for (int i = 0; i < f->n; ++i) if (f->f[i].y1 > y + 0.01f && (best < 0 || f->f[i].y1 < best)) best = f->f[i].y1;
    return best;
}

static float clear_y(const Bfc *f, int side, float y)
{
    for (int i = 0; i < f->n; ++i)
        if ((side == FL_BOTH || (side == FL_RIGHT) == f->f[i].right) && f->f[i].y1 > y) y = f->f[i].y1;
    return y;
}

/* Lays out and places a float; y is the earliest position. All coordinates in the BFC. */
static void place_float(Box *b, Bfc *f, float x0, float x1, float y, float *ox, float *oy)
{
    float cw = x1 - x0;
    edges(b, cw);
    float w = b->kind == B_REPLACED ? -1 : css_width(b, cw);
    if (w < 0 && b->kind != B_REPLACED) w = clamp_w(b, shrink_to_fit(b, cw), cw);
    layout_box(b, cw, -1, w, -1, 0, 0, 0);
    float mw = b->w + b->m[1] + b->m[3], mh = b->h + b->m[0] + b->m[2], l, r;
    if (b->st->clear) y = clear_y(f, b->st->clear, y);
    for (int i = 0; i < f->n; ++i) if (f->f[i].y0 > y) y = f->f[i].y0; /* not above earlier floats */
    for (;;) {
        band(f, y, mh, x0, x1, &l, &r);
        if (r - l >= mw - 0.5f || (l <= x0 && r >= x1)) break;
        float n = next_float_end(f, y);
        if (n < 0) break;
        y = n;
    }
    int right = b->st->flt == FL_RIGHT;
    float x = right ? r - mw : l;
    if (f->n == f->cap) {
        int cap = f->cap ? f->cap * 2 : 8;
        FloatBox *v = (FloatBox *)ar_alloc(L->a, (size_t)cap * sizeof(FloatBox));
        if (f->n) memcpy(v, f->f, (size_t)f->n * sizeof(FloatBox));
        f->f = v;
        f->cap = cap;
    }
    f->f[f->n++] = (FloatBox){ x, x + mw, y, y + mh, (uint8_t)right };
    *ox = x + b->m[3];
    *oy = y + b->m[0];
}

/* ===================== Lines ===================== */

static float line_px(const Style *st) { return st->line_h < 0 ? -st->line_h * st->font_px : st->line_h; }

static float v_shift(const Box *b, const Box *block) /* baseline shift of nested sub/sup etc., positive = down */
{
    float s = 0;
    for (; b && b != block; b = b->parent) {
        if (b->kind != B_INLINE) continue;
        const Style *p = b->parent ? b->parent->st : b->st;
        if (b->st->valign == VA_SUB) s += p->font_px * 0.2f;
        else if (b->st->valign == VA_SUPER) s -= p->font_px * 0.36f;
        else if (b->st->valign == VA_LENGTH) s -= b->st->valign_px;
    }
    return s;
}

/* First (or last) text baseline below the top of the border box, -1 if none */
static float baseline_of(const Box *b, int last)
{
    float r = -1;
    if (b->kind == B_REPLACED) return -1;
    if (b->inl_ctx) {
        for (const Frag *f = b->frags; f; f = f->next) {
            if (f->t) { r = f->base; }
            else if (!f->deco_box && f->box) { float x = baseline_of(f->box, last); r = x >= 0 ? f->y + x : f->y + f->h; }
            if (r >= 0 && !last) return r;
        }
        return r;
    }
    for (const Box *x = b->first; x; x = x->next) {
        if (out_of_flow(x)) continue;
        float y = baseline_of(x, last);
        if (y >= 0) { r = y + x->y; if (!last || b->st->display == D_FLEX || b->st->display == D_INLINE_FLEX) return r; }
    }
    return r;
}

static Frag *add_frag(Box *b, float x, float y, float w, float h, Box *src)
{
    Frag *f = (Frag *)ar_alloc(L->a, sizeof(Frag));
    f->x = x; f->y = y; f->w = w; f->h = h; f->box = src;
    if (b->last_frag) b->last_frag->next = f; else b->frags = f;
    b->last_frag = f;
    return f;
}

static int has_deco(const Style *s) { return (s->bg >> 24) || s->bw[0] > 0 || s->bw[1] > 0 || s->bw[2] > 0 || s->bw[3] > 0 || s->bg_img || s->grads || s->mask_img || s->shadow; }

static void layout_atom(Box *b, float cw)
{
    edges(b, cw);
    if (b->kind == B_REPLACED) { layout_box(b, cw, -1, -1, -1, 0, 0, 0); return; }
    float w = css_width(b, cw);
    if (w < 0) w = shrink_to_fit(b, cw);
    layout_box(b, cw, -1, clamp_w(b, w, cw), -1, 0, 0, 0);
}

#define OPEN_MAX 24

static float inline_layout(Box *b, float cw, Bfc *bfc, float ox, float oy)
{
    float px = b->p[3] + b->st->bw[3], py = b->p[0] + b->st->bw[0]; /* content origin in b */
    items_of(b);
    const Item *it = (const Item *)b->items;
    int n = b->n_items, i = 0, off = 0, floats_done = 0, first_line = 1;
    float y = 0, strut = line_px(b->st);
    Box *open[OPEN_MAX];
    int n_open = 0;
    b->frags = b->last_frag = 0;

    for (int k = 0; k < n; ++k) if (it[k].type == I_ATOM) layout_atom(it[k].box, cw);

    while (i < n) {
        if (++g_steps > 4000000) break;
        while (i < n && off == 0 && it[i].type == I_SPACE && !it[i].keep) ++i;
        if (i >= n) break;
        float l, r, x = first_line ? b->st->indent : 0;
        band(bfc, oy + y, strut, ox, ox + cw, &l, &r);
        float avail = r - l, trail = 0;
        int j = i, end = -1, end_off = 0, brk = -1, any = 0, forced = 0;
        float brk_x = 0, brk_trail = 0;
        Box *deferred[8];
        int n_def = 0;

        for (; j < n; ++j) {
            const Item *t = &it[j];
            if (t->type == I_FLOAT) {
                if (j < floats_done) continue;
                floats_done = j + 1;
                edges(t->box, cw);
                float w = t->box->kind == B_REPLACED ? -1 : css_width(t->box, cw);
                if (w < 0) { intrinsic(t->box); w = t->box->max_w; }
                if (any && x + w > avail && n_def < 8) { deferred[n_def++] = t->box; continue; }
                float fx, fy;
                place_float(t->box, bfc, ox, ox + cw, oy + y, &fx, &fy);
                t->box->x = fx - ox + px;
                t->box->y = fy - oy + py;
                band(bfc, oy + y, strut, ox, ox + cw, &l, &r);
                avail = r - l;
                continue;
            }
            if (t->type == I_ABS) { t->box->x = px + l - ox + x; t->box->y = py + y; continue; }
            if (t->type == I_BREAK) { end = j + 1; forced = 1; break; }
            if (t->type == I_SPACE) {
                x += t->w;
                trail += t->w;
                if (!t->nowrap) { brk = j + 1; brk_x = x; brk_trail = trail; }
                continue;
            }
            float w = t->w;
            const char *txt = t->t;
            int len = t->len;
            if (t->type == I_ATOM) {
                w = t->box->w + t->box->m[1] + t->box->m[3];
                if (any && !t->nowrap && brk != j) { brk = j; brk_x = x; brk_trail = trail; }
            } else if (t->type == I_TEXT && j == i && off) { txt += off; len -= off; w = font_width(t->box->st, txt, len); }

            if (x + w > avail + 0.05f && (t->type == I_TEXT || t->type == I_ATOM) && !t->nowrap) {
                if (brk > i) { end = brk; x = brk_x; trail = brk_trail; break; }
                if (avail < cw - 0.5f) { /* squeezed by floats: move down */
                    float ny = next_float_end(bfc, oy + y);
                    if (ny > oy + y) { end = -2; y = ny - oy; break; }
                }
                if (t->type == I_TEXT && t->box->st->wrap_any) { /* split inside the word */
                    const char *q = txt, *e = txt + len;
                    float cx = x;
                    while (q < e) {
                        const char *z = q;
                        utf8_next(&z, e);
                        float cwid = font_width(t->box->st, q, (int)(z - q));
                        if (cx + cwid > avail && (q > txt || any)) break;
                        cx += cwid;
                        q = z;
                    }
                    if (q < e) { x = cx; trail = 0; end = j; end_off = (int)(q - t->t); break; }
                }
            }
            x += w;
            if (t->type == I_TEXT || t->type == I_ATOM) { any = 1; trail = 0; }
            else if (t->type == I_OPEN || t->type == I_CLOSE) { if (w > 0) trail = 0; }
            if ((t->type == I_TEXT && t->brk && !t->nowrap) || (t->type == I_ATOM && !t->nowrap)) { brk = j + 1; brk_x = x; brk_trail = trail; }
        }
        if (end == -2) continue;
        if (end < 0) end = n;
        float width = x - trail;

        /* Vertical metrics: distances from the baseline */
        float a, d, up, down, tall = 0;
        font_metrics(b->st, &a, &d);
        up = a + (strut - a - d) / 2;
        down = strut - up;
        for (int k = i; k < end + (end_off ? 1 : 0) && k < n; ++k) {
            const Item *t = &it[k];
            if (t->type == I_TEXT) {
                float s = v_shift(t->box, b), lh = line_px(t->box->st);
                font_metrics(t->box->st, &a, &d);
                float u = a + (lh - a - d) / 2;
                up = fmax2(up, u - s);
                down = fmax2(down, lh - u + s);
            } else if (t->type == I_ATOM) {
                float h = t->box->h + t->box->m[0] + t->box->m[2];
                int va = t->box->st->valign;
                if (va == VA_TOP || va == VA_BOTTOM) { tall = fmax2(tall, h); continue; }
                float base = baseline_of(t->box, 1), s = v_shift(t->box->parent, b);
                base = (base < 0 || t->box->st->overflow) ? h : base + t->box->m[0];
                if (t->box->kind == B_REPLACED && is_control(t->box->node)) base = t->box->m[0] + (t->box->h + t->box->st->font_px * 0.7f) / 2;
                if (va == VA_MIDDLE) base = h / 2 + b->st->font_px * 0.25f;
                else if (va == VA_SUB) s += b->st->font_px * 0.2f;
                else if (va == VA_SUPER) s -= b->st->font_px * 0.36f;
                else if (va == VA_LENGTH) s -= t->box->st->valign_px;
                up = fmax2(up, base - s);
                down = fmax2(down, h - base + s);
            }
        }
        if (up + down < tall) down = tall - up;
        float base = y + up, lh = up + down;

        /* Horizontal position */
        float gap = 0, free_w = avail - width;
        float sx = l - ox + (first_line ? b->st->indent : 0);
        if (free_w > 0) {
            if (b->st->align == TA_CENTER) sx += free_w / 2;
            else if (b->st->align == TA_RIGHT) sx += free_w;
            else if (b->st->align == TA_JUSTIFY && !forced && end < n) {
                int cnt = 0, lastw = i;
                for (int k = i; k < end; ++k) if (it[k].type == I_TEXT || it[k].type == I_ATOM) lastw = k;
                for (int k = i; k < lastw; ++k) if (it[k].type == I_SPACE) ++cnt;
                if (cnt) gap = free_w / (float)cnt;
            }
        }
        x = sx;
        Frag *deco[OPEN_MAX] = {0};
        for (int k = 0; k < n_open && k < OPEN_MAX; ++k)
            if (has_deco(open[k]->st)) deco[k] = add_frag(b, px + x, 0, 0, 0, open[k]);

        for (int k = i; k < n && k < end + (end_off ? 1 : 0); ++k) {
            const Item *t = &it[k];
            if (t->type == I_SPACE) {
                /* underline or background runs through the space */
                if (t->box->st->deco && k > i && k + 1 < end) {
                    float s = v_shift(t->box, b);
                    font_metrics(t->box->st, &a, &d);
                    Frag *f = add_frag(b, px + x, py + base + s - a, t->w + gap, a + d, t->box);
                    f->t = " "; f->len = 1; f->base = py + base + s;
                }
                x += t->w + gap;
            } else if (t->type == I_TEXT) {
                const char *txt = t->t;
                int len = t->len;
                float w = t->w;
                if (k == i && off) { txt += off; len -= off; }
                if (k == end && end_off) len = (int)(t->t + end_off - txt);
                if (len != t->len) w = font_width(t->box->st, txt, len);
                float s = v_shift(t->box, b);
                font_metrics(t->box->st, &a, &d);
                Frag *f = add_frag(b, px + x, py + base + s - a, w, a + d, t->box);
                f->t = txt; f->len = len; f->base = py + base + s;
                x += w;
            } else if (t->type == I_ATOM) {
                Box *o = t->box;
                float h = o->h + o->m[0] + o->m[2], top;
                int va = o->st->valign;
                float bs = baseline_of(o, 1), s = v_shift(o->parent, b);
                bs = (bs < 0 || o->st->overflow) ? h : bs + o->m[0];
                if (o->kind == B_REPLACED && is_control(o->node)) bs = o->m[0] + (o->h + o->st->font_px * 0.7f) / 2;
                if (va == VA_MIDDLE) bs = h / 2 + b->st->font_px * 0.25f;
                else if (va == VA_SUB) s += b->st->font_px * 0.2f;
                else if (va == VA_SUPER) s -= b->st->font_px * 0.36f;
                else if (va == VA_LENGTH) s -= o->st->valign_px;
                top = va == VA_TOP ? y : va == VA_BOTTOM ? y + lh - h : base - bs + s;
                o->x = px + x + o->m[3];
                o->y = py + top + o->m[0];
                add_frag(b, o->x, o->y, o->w, o->h, o);
                x += o->w + o->m[1] + o->m[3];
            } else if (t->type == I_OPEN) {
                if (n_open < OPEN_MAX) {
                    deco[n_open] = has_deco(t->box->st) ? add_frag(b, px + x + t->box->m[3], 0, 0, 0, t->box) : 0;
                    if (deco[n_open]) deco[n_open]->edge_l = 1;
                    open[n_open] = t->box;
                }
                ++n_open;
                x += t->w;
            } else if (t->type == I_CLOSE) {
                if (n_open > 0) --n_open;
                if (n_open < OPEN_MAX && deco[n_open]) {
                    Frag *f = deco[n_open];
                    float s = v_shift(t->box, b);
                    font_metrics(t->box->st, &a, &d);
                    f->deco_box = 1;
                    f->edge_r = 1;
                    f->w = px + x + t->w - t->box->m[1] - f->x;
                    f->y = py + base + s - a - t->box->p[0] - t->box->st->bw[0];
                    f->h = a + d + t->box->p[0] + t->box->p[2] + t->box->st->bw[0] + t->box->st->bw[2];
                    deco[n_open] = 0;
                }
                x += t->w;
            }
        }
        for (int k = 0; k < n_open && k < OPEN_MAX; ++k) {
            Frag *f = deco[k];
            if (!f) continue;
            float s = v_shift(open[k], b);
            font_metrics(open[k]->st, &a, &d);
            f->deco_box = 1;
            f->w = fmax2(px + fmin2(x, sx + width) - f->x, 0);
            f->y = py + base + s - a - open[k]->p[0] - open[k]->st->bw[0];
            f->h = a + d + open[k]->p[0] + open[k]->p[2] + open[k]->st->bw[0] + open[k]->st->bw[2];
        }

        /* Lines that hold nothing but floats or empty wrappers take no space */
        int visible = any || forced;
        for (int k = i; k < end && !visible; ++k) visible = (it[k].type == I_SPACE && it[k].keep) || ((it[k].type == I_OPEN || it[k].type == I_CLOSE) && it[k].w > 0);
        if (visible) { y += lh; first_line = 0; }
        for (int k = 0; k < n_def; ++k) {
            float fx, fy;
            place_float(deferred[k], bfc, ox, ox + cw, oy + y, &fx, &fy);
            deferred[k]->x = fx - ox + px;
            deferred[k]->y = fy - oy + py;
        }
        i = end;
        off = end_off;
    }
    return y;
}

/* ===================== Blocks ===================== */

static float collapse(float a, float b) { return a >= 0 && b >= 0 ? fmax2(a, b) : a < 0 && b < 0 ? fmin2(a, b) : a + b; }

static int margins_through(const Box *b) /* may the first/last child's margin collapse with b's? */
{
    return !is_bfc(b) && !b->inl_ctx && b->kind == B_BLOCK;
}

static Box *first_flow(const Box *b) { Box *x = b->first; while (x && out_of_flow(x)) x = x->next; return x; }

static float top_margin(Box *b, float cbw, int depth)
{
    float m = b->st->m[0].kind == L_LEN ? res(&b->st->m[0], cbw) : 0;
    if (depth < 40 && margins_through(b) && b->st->bw[0] == 0 && res(&b->st->p[0], cbw) <= 0) {
        Box *x = first_flow(b);
        if (x && !x->st->clear) m = collapse(m, top_margin(x, cbw, depth + 1));
    }
    return m;
}

static float block_layout(Box *b, float cw, float ch, Bfc *bfc, float ox, float oy)
{
    float px = b->p[3] + b->st->bw[3], py = b->p[0] + b->st->bw[0], y = 0, pend = 0;
    int first = 1, through = margins_through(b);
    int hoist = through && b->st->bw[0] == 0 && b->p[0] <= 0;

    for (Box *x = b->first; x; x = x->next) {
        if (++g_steps > 4000000) break;
        if (is_abs(x)) { x->x = px; x->y = py + y + pend; continue; }
        if (x->st->flt) {
            float fx, fy;
            place_float(x, bfc, ox, ox + cw, oy + y + (first && hoist ? 0 : pend), &fx, &fy);
            x->x = fx - ox + px;
            x->y = fy - oy + py;
            continue;
        }
        float mt = top_margin(x, cw, 0);
        float at = (first && hoist) ? y : y + collapse(pend, mt);
        if (x->st->clear) { float c = clear_y(bfc, x->st->clear, oy + at) - oy; if (c > at) at = c; }

        edges(x, cw);
        float left = 0, avail = cw, fw = -1;
        int d = x->st->display;
        if (is_bfc(x) && bfc->n) { /* tables, clipped boxes etc. stay beside floats */
            float l, r, need;
            for (;;) {
                float w = css_width(x, cw);
                band(bfc, oy + at, 1, ox, ox + cw, &l, &r);
                if (l <= ox && r >= ox + cw) break;
                intrinsic(x);
                need = w >= 0 ? w + x->m[1] + x->m[3] : x->min_w;
                if (r - l >= need - 0.5f && r - l > 40) break;
                float ny = next_float_end(bfc, oy + at);
                if (ny < 0) break;
                at = ny - oy;
            }
            left = l - ox;
            avail = r - l;
        }
        if (x->kind != B_REPLACED) {
            fw = css_width(x, cw);
            if (fw < 0) fw = (d == D_TABLE || x->atom) ? shrink_to_fit(x, avail) : avail - x->m[1] - x->m[3];
            fw = clamp_w(x, fw, cw);
        }
        layout_box(x, cw, ch, fw, -1, is_bfc(x) ? 0 : bfc, ox + left + x->m[3], oy + at);

        /* Horizontal auto margins, and <center> */
        float spare = avail - x->w - x->m[1] - x->m[3];
        if (spare > 0) {
            int al = x->st->m[3].kind == L_AUTO, ar = x->st->m[1].kind == L_AUTO;
            if (al && ar) x->m[3] = spare / 2;
            else if (al) x->m[3] = spare;
            else if (!ar && b->node && b->node->tag == T_center && b->st->align == TA_CENTER) x->m[3] += spare / 2;
        }
        x->x = px + left + x->m[3];
        x->y = py + at;
        if (x->h <= 0.01f && !x->frags && !is_bfc(x)) { /* empty: margins collapse through it */
            if (!(first && hoist)) pend = collapse(collapse(pend, mt), x->cmb);
            continue;
        }
        y = at + x->h;
        pend = x->cmb;
        first = 0;
    }
    b->cmb = 0;
    if (through && b->st->bw[2] == 0 && b->p[2] <= 0 && b->st->h.kind != L_LEN) b->cmb = pend; /* handed to the parent */
    else y += pend;
    return fmax2(y, 0);
}

/* ===================== Tables ===================== */

static Table *table_info(Box *b)
{
    if (b->items) return (Table *)b->items;
    Table *t = (Table *)ar_alloc(L->a, sizeof(Table));
    b->items = t;
    int cells = 0, rows = 0, cols = 0;
    for (int pass = 0; pass < 2; ++pass) {
        int occ[256] = {0}, r = -1, c = 0, k = 0;
        Box *implicit = 0;
        for (Box *g = b->first; g; g = g->next) {
            if (g->st->display == D_CAPTION || out_of_flow(g)) continue;
            int group = g->st->display == D_ROW_GROUP;
            for (Box *row = group ? g->first : g; row; row = group ? row->next : 0) {
                if (out_of_flow(row)) continue;
                int is_row = row->st->display == D_ROW;
                Box *cell = is_row ? row->first : row;
                if (is_row || implicit != (group ? g : b)) {
                    ++r;
                    c = 0;
                    if (pass) t->row[r] = is_row ? row : 0;
                    implicit = is_row ? 0 : (group ? g : b);
                    for (int i = 0; i < 256; ++i) if (occ[i] > 0) --occ[i];
                }
                for (; cell; cell = is_row ? cell->next : 0) {
                    if (out_of_flow(cell)) continue;
                    while (c < 255 && occ[c] > 0) ++c;
                    int cs = cell->colspan, rs = cell->rowspan;
                    if (c + cs > 256) cs = 256 - c;
                    if (cs < 1) break;
                    if (pass) t->cell[k] = (TCell){ cell, r, c, rs > rows - r ? rows - r : rs, cs };
                    ++k;
                    for (int i = 0; i < cs; ++i) occ[c + i] = rs;
                    c += cs;
                    if (c > cols) cols = c;
                }
            }
        }
        if (!pass) {
            cells = k;
            rows = r + 1;
            t->cell = (TCell *)ar_alloc(L->a, (size_t)(cells + 1) * sizeof(TCell));
            t->row = (Box **)ar_alloc(L->a, (size_t)(rows + 1) * sizeof(Box *));
        }
    }
    t->ncell = cells;
    t->nrow = rows;
    t->ncol = cols;
    t->cmin = (float *)ar_alloc(L->a, (size_t)(cols + 1) * 4 * sizeof(float));
    t->cmax = t->cmin + cols + 1;
    t->cpct = t->cmax + cols + 1;
    t->cfix = t->cpct + cols + 1;
    t->sx = b->st->collapse ? 0 : b->st->spacing_x;
    t->sy = b->st->collapse ? 0 : b->st->spacing_y;
    if (b->st->collapse) /* neighbouring borders overlap by one line */
        for (int i = 0; i < cells; ++i) if (t->cell[i].b->st->bw[3] > 0 || t->cell[i].b->st->bw[1] > 0) { t->sx = t->sy = -fmin2(fmax2(t->cell[i].b->st->bw[3], t->cell[i].b->st->bw[1]), 2); break; }

    int ci = 0;
    for (Node *n = b->node ? b->node->first : 0; n && ci < cols; n = n->next) { /* <col width> */
        if (n->is_text || (n->tag != T_colgroup && n->tag != T_col)) continue;
        for (Node *x = n->tag == T_col ? n : n->first; x && ci < cols; x = n->tag == T_col ? 0 : x->next) {
            if (x->is_text || x->tag != T_col || !x->style) continue;
            const char *sp = attr(x, "span");
            for (int k = sp ? atoi(sp) : 1; k > 0 && ci < cols; --k, ++ci)
                if (x->style->w.kind == L_LEN) { if (x->style->w.pct > 0) t->cpct[ci] = x->style->w.pct; else t->cfix[ci] = x->style->w.px; }
        }
    }
    for (int i = 0; i < cells; ++i) {
        TCell *c = &t->cell[i];
        intrinsic(c->b);
        if (c->cs != 1) continue;
        t->cmin[c->c] = fmax2(t->cmin[c->c], c->b->min_w);
        t->cmax[c->c] = fmax2(t->cmax[c->c], c->b->max_w);
        const Len *w = &c->b->st->w;
        if (w->kind == L_LEN && w->pct > 0) t->cpct[c->c] = fmax2(t->cpct[c->c], w->pct);
        else if (w->kind == L_LEN) t->cfix[c->c] = fmax2(t->cfix[c->c], c->b->max_w);
    }
    for (int i = 0; i < cols; ++i) if (t->cfix[i] > 0) { t->cmax[i] = fmax2(t->cfix[i], t->cmin[i]); }
    for (int i = 0; i < cells; ++i) { /* spanning cells widen their columns evenly by current size */
        TCell *c = &t->cell[i];
        if (c->cs == 1) continue;
        float mn = t->sx * (float)(c->cs - 1), mx = mn;
        for (int k = 0; k < c->cs; ++k) { mn += t->cmin[c->c + k]; mx += t->cmax[c->c + k]; }
        float dn = c->b->min_w - mn, dx = c->b->max_w - mx, tot = fmax2(mx - t->sx * (float)(c->cs - 1), 0);
        for (int k = 0; k < c->cs; ++k) {
            float share = tot > 0 ? t->cmax[c->c + k] / tot : 1.0f / (float)c->cs;
            if (dn > 0) t->cmin[c->c + k] += dn * share;
            if (dx > 0) t->cmax[c->c + k] += dx * share;
            t->cmax[c->c + k] = fmax2(t->cmax[c->c + k], t->cmin[c->c + k]);
        }
    }
    return t;
}

static void shift_content(Box *b, float dy)
{
    if (dy == 0) return;
    for (Frag *f = b->frags; f; f = f->next) { f->y += dy; f->base += dy; if (!f->t && !f->deco_box && f->box) f->box->y += dy; }
    if (!b->inl_ctx) for (Box *x = b->first; x; x = x->next) x->y += dy;
    else {
        const Item *it = (const Item *)b->items;
        for (int i = 0; i < b->n_items; ++i) if (it[i].type == I_FLOAT || it[i].type == I_ABS) it[i].box->y += dy;
    }
}

static float table_layout(Box *b, float cw)
{
    Table *t = table_info(b);
    float px = b->p[3] + b->st->bw[3], py = b->p[0] + b->st->bw[0], y = 0;
    int nc = t->ncol, nr = t->nrow;

    for (Box *x = b->first; x; x = x->next) {
        if (x->st->display != D_CAPTION) continue;
        edges(x, cw);
        layout_box(x, cw, -1, fmax2(cw - x->m[1] - x->m[3], 0), -1, 0, 0, 0);
        x->x = px + x->m[3];
        x->y = py + y + x->m[0];
        y += x->h + x->m[0] + x->m[2];
    }
    if (!nc || !nr) return y;

    /* Column widths */
    float *w = (float *)ar_alloc(L->a, (size_t)(nc + 1) * 2 * sizeof(float)), *cx = w + nc + 1;
    float room = cw - t->sx * (float)(nc + 1), sum = 0, flex = 0;
    int fixed_layout = 0;
    float pct_total = 0;
    for (int i = 0; i < nc; ++i) {
        w[i] = t->cmin[i];
        if (t->cpct[i] > 0 && pct_total < 1) { float p = fmin2(t->cpct[i], 1 - pct_total); pct_total += p; w[i] = fmax2(w[i], p * room); }
        sum += w[i];
    }
    if (sum > room + 0.5f && pct_total > 0) { /* percentages do not fit: give back down to the minimum */
        float over = sum - room, give = 0;
        for (int i = 0; i < nc; ++i) give += w[i] - t->cmin[i];
        if (give > 0) { float k = fmin2(over / give, 1); sum = 0; for (int i = 0; i < nc; ++i) { w[i] -= (w[i] - t->cmin[i]) * k; sum += w[i]; } }
    }
    float extra = room - sum;
    if (extra > 0) {
        for (int i = 0; i < nc; ++i) if (t->cpct[i] <= 0) flex += t->cmax[i] - w[i];
        float k = flex > 0 ? fmin2(extra / flex, 1) : 0;
        for (int i = 0; i < nc; ++i) if (t->cpct[i] <= 0) { float a = (t->cmax[i] - w[i]) * k; w[i] += a; extra -= a; }
        if (extra > 0.01f) { /* still room: widen columns without a fixed width first */
            float tot = 0;
            int cnt = 0;
            for (int i = 0; i < nc; ++i) if (t->cpct[i] <= 0 && t->cfix[i] <= 0) { tot += w[i]; ++cnt; }
            fixed_layout = !cnt;
            if (fixed_layout) for (int i = 0; i < nc; ++i) { tot += w[i]; ++cnt; }
            for (int i = 0; i < nc; ++i)
                if (fixed_layout || (t->cpct[i] <= 0 && t->cfix[i] <= 0)) w[i] += tot > 0 ? extra * w[i] / tot : extra / (float)cnt;
        }
    }
    float x = t->sx > 0 ? t->sx : 0;
    for (int i = 0; i < nc; ++i) { cx[i] = x; x += w[i] + t->sx; }

    /* Cells and row heights */
    float *rh = (float *)ar_alloc(L->a, (size_t)(nr + 1) * 3 * sizeof(float)), *ry = rh + nr + 1, *rb = ry + nr + 1;
    for (int r = 0; r < nr; ++r) if (t->row[r] && t->row[r]->st->h.kind == L_LEN) rh[r] = t->row[r]->st->h.px;
    for (int i = 0; i < t->ncell; ++i) {
        TCell *c = &t->cell[i];
        float ww = t->sx * (float)(c->cs - 1);
        for (int k = 0; k < c->cs; ++k) ww += w[c->c + k];
        edges(c->b, cw);
        layout_box(c->b, ww, -1, ww, -1, 0, 0, 0);
        if (c->rs == 1) rh[c->r] = fmax2(rh[c->r], c->b->h);
        if (c->b->st->valign == VA_BASELINE && c->rs == 1) { float bl = baseline_of(c->b, 0); if (bl > rb[c->r]) rb[c->r] = bl; }
    }
    for (int i = 0; i < t->ncell; ++i) {
        TCell *c = &t->cell[i];
        if (c->rs == 1) continue;
        float have = t->sy * (float)(c->rs - 1);
        for (int k = 0; k < c->rs; ++k) have += rh[c->r + k];
        if (c->b->h > have) for (int k = 0; k < c->rs; ++k) rh[c->r + k] += (c->b->h - have) / (float)c->rs;
    }
    y += t->sy > 0 ? t->sy : 0;
    for (int r = 0; r < nr; ++r) { ry[r] = y; y += rh[r] + t->sy; }
    if (t->sy < 0) y -= t->sy;
    float want = css_height(b, -1) - edge_h(b);
    if (want > y && nr) { float add = (want - y) / (float)nr, acc = 0; for (int r = 0; r < nr; ++r) { ry[r] += acc; rh[r] += add; acc += add; } y = want; }

    /* Positions: groups and rows span the table so that their backgrounds can be painted */
    for (Box *g = b->first; g; g = g->next)
        if (g->st->display == D_ROW_GROUP) { g->x = px; g->y = py; g->w = cw; g->h = 0; }
    for (int r = 0; r < nr; ++r) {
        Box *row = t->row[r];
        if (!row) continue;
        int grp = row->parent != b;
        row->x = (grp ? 0 : px) + (t->sx > 0 ? t->sx : 0);
        row->w = cw - 2 * (t->sx > 0 ? t->sx : 0);
        row->y = (grp ? 0 : py) + ry[r];
        row->h = rh[r];
        if (grp) {
            Box *g = row->parent;
            if (g->h == 0) { g->y = py + ry[r]; }
            row->y = py + ry[r] - g->y;
            g->h = row->y + row->h;
        }
    }
    for (int i = 0; i < t->ncell; ++i) {
        TCell *c = &t->cell[i];
        Box *o = c->b;
        float h = t->sy * (float)(c->rs - 1);
        for (int k = 0; k < c->rs; ++k) h += rh[c->r + k];
        float free_h = h - o->h, dy = 0;
        int va = o->st->valign;
        if (va == VA_MIDDLE) dy = free_h / 2;
        else if (va == VA_BOTTOM) dy = free_h;
        else if (va == VA_BASELINE && c->rs == 1) { float bl = baseline_of(o, 0); if (bl >= 0) dy = fmin2(rb[c->r] - bl, free_h); }
        if (dy < 0) dy = 0;
        o->h = h;
        shift_content(o, dy);
        o->shift = dy;
        o->x = px + cx[c->c];
        o->y = py + ry[c->r];
        for (Box *q = o->parent; q && q != b; q = q->parent) { o->x -= q->x; o->y -= q->y; }
    }
    return y;
}

/* ===================== Flexbox ===================== */

typedef struct { Box *b; float base, w, mn, mx, grow, shrink; uint8_t frozen; } FItem;

static int by_order(const void *a, const void *b) { return ((const Box *)a)->st->order - ((const Box *)b)->st->order; }

static Box **flow_items(Box *b, int *n)
{
    int k = 0, sort = 0;
    for (Box *x = b->first; x; x = x->next) if (!is_abs(x)) { ++k; sort |= x->st->order; } else { x->x = b->p[3] + b->st->bw[3]; x->y = b->p[0] + b->st->bw[0]; }
    Box **v = (Box **)ar_alloc(L->a, (size_t)(k + 1) * sizeof(Box *));
    k = 0;
    for (Box *x = b->first; x; x = x->next) if (!is_abs(x)) v[k++] = x;
    if (sort) sort_ptrs((void **)v, k, by_order);
    *n = k;
    return v;
}

static void spread(int mode, float free_s, int n, float *start, float *gap)
{
    *start = 0;
    *gap = 0;
    if (free_s <= 0 && mode != AL_CENTER && mode != AL_END) return;
    if (mode == AL_CENTER) *start = free_s / 2;
    else if (mode == AL_END) *start = free_s;
    else if (mode == AL_BETWEEN && n > 1) *gap = free_s / (float)(n - 1);
    else if (mode == AL_AROUND) { *gap = free_s / (float)n; *start = *gap / 2; }
    else if (mode == AL_EVENLY) { *gap = free_s / (float)(n + 1); *start = *gap; }
}

static void stretch_to(Box *x, float cw, float h) /* h: border box */
{
    const Style *s = x->st;
    if (definite(&s->max_h, -1)) h = fmin2(h, res(&s->max_h, 0) + (s->border_box ? 0 : edge_h(x)));
    if (h <= x->h + 0.01f) return;
    int d = s->display;
    if (x->node && x->node->tag == T_button && (d == D_BLOCK || d == D_INLINE_BLOCK)) { x->shift = (h - x->h) / 2; shift_content(x, x->shift); }
    if (d == D_FLEX || d == D_INLINE_FLEX || d == D_GRID) layout_box(x, cw, -1, x->w, h, 0, 0, 0);
    x->h = h;
}

static float flex_layout(Box *b, float cw, float ch)
{
    const Style *st = b->st;
    float px = b->p[3] + st->bw[3], py = b->p[0] + st->bw[0];
    int n, column = st->fdir & 1, rev = st->fdir & 2;
    Box **v = flow_items(b, &n);
    if (!n) return 0;
    FItem *f = (FItem *)ar_alloc(L->a, (size_t)n * sizeof(FItem));
    for (int i = 0; i < n; ++i) { f[i].b = rev ? v[n - 1 - i] : v[i]; edges(f[i].b, cw); }

    if (column) {
        float y = 0, grow = 0;
        for (int i = 0; i < n; ++i) {
            Box *x = f[i].b;
            int al = x->st->self ? x->st->self : st->items;
            float w = x->kind == B_REPLACED ? -1 : css_width(x, cw), avail = cw - x->m[1] - x->m[3];
            int autos = x->st->m[1].kind == L_AUTO || x->st->m[3].kind == L_AUTO;
            if (w < 0 && x->kind != B_REPLACED) w = ((al == AL_AUTO || al == AL_STRETCH) && !autos && x->st->display != D_TABLE) ? avail : shrink_to_fit(x, cw);
            if (x->kind != B_REPLACED) w = clamp_w(x, w, cw);
            layout_box(x, cw, ch, w, -1, 0, 0, 0);
            if (definite(&x->st->basis, ch) && (x->st->basis.px > 0 || x->st->basis.pct > 0)) x->h = fmax2(x->h, res(&x->st->basis, ch));
            float spare = avail - x->w;
            x->x = px + x->m[3];
            if (x->st->m[3].kind == L_AUTO && x->st->m[1].kind == L_AUTO) x->x += spare / 2;
            else if (x->st->m[3].kind == L_AUTO || al == AL_END) x->x += spare;
            else if (al == AL_CENTER) x->x += spare / 2;
            y += x->h + x->m[0] + x->m[2] + (i ? st->gap_y : 0);
            grow += x->st->grow;
        }
        float free_s = ch >= 0 ? ch - y : 0, at = 0, gap = 0;
        int autos = 0;
        if (free_s > 0) for (int i = 0; i < n; ++i) autos += (f[i].b->st->m[0].kind == L_AUTO) + (f[i].b->st->m[2].kind == L_AUTO);
        if (free_s > 0 && grow > 0) {
            for (int i = 0; i < n; ++i) if (f[i].b->st->grow > 0) stretch_to(f[i].b, cw, f[i].b->h + free_s * f[i].b->st->grow / fmax2(grow, 1));
            free_s = 0;
        }
        if (!autos) spread(st->justify, free_s, n, &at, &gap);
        for (int i = 0; i < n; ++i) {
            Box *x = f[i].b;
            float a = autos ? free_s / (float)autos : 0;
            if (x->st->m[0].kind == L_AUTO) at += a;
            x->y = py + at + x->m[0];
            at += x->h + x->m[0] + x->m[2] + st->gap_y + gap;
            if (x->st->m[2].kind == L_AUTO) at += a;
        }
        return y;
    }

    for (int i = 0; i < n; ++i) {
        Box *x = f[i].b;
        float mm = x->m[1] + x->m[3], e = edge_w(x), w;
        intrinsic(x);
        edges(x, cw);
        if (definite(&x->st->basis, cw)) w = fmax2(res(&x->st->basis, cw) + (x->st->border_box ? 0 : e), e);
        else if (x->kind == B_REPLACED) { float iw, ih; replaced_size(x, cw, ch, &iw, &ih); w = iw + e; }
        else { w = css_width(x, cw); if (w < 0) w = x->max_w - mm; }
        f[i].mn = x->st->min_w.kind == L_LEN ? min_width(x, cw) : x->st->overflow ? e : fmin2(x->min_w - mm, x->st->w.kind == L_LEN && x->st->w.pct == 0 ? w : 1e9f);
        f[i].mx = definite(&x->st->max_w, cw) ? res(&x->st->max_w, cw) + (x->st->border_box ? 0 : e) : 1e9f;
        f[i].base = w;
        f[i].w = fmax2(fmin2(w, f[i].mx), f[i].mn);
        f[i].grow = x->st->grow;
        f[i].shrink = x->st->shrink;
    }
    float y = 0;
    for (int i = 0; i < n; ) {
        int j = i;
        float used = 0;
        while (j < n) {
            float w = f[j].w + f[j].b->m[1] + f[j].b->m[3] + (j > i ? st->gap_x : 0);
            if (st->fwrap && j > i && used + w > cw + 0.5f) break;
            used += w;
            ++j;
        }
        /* Distribute free space; items that hit a limit are frozen */
        int cnt = j - i;
        float gaps = st->gap_x * (float)(cnt - 1), fixed = gaps;
        for (int k = i; k < j; ++k) { fixed += f[k].b->m[1] + f[k].b->m[3]; f[k].frozen = 0; }
        float hyp = fixed;
        for (int k = i; k < j; ++k) hyp += f[k].w;
        int growing = hyp < cw;
        for (int round = 0; round < 6; ++round) {
            float sum = fixed, fac = 0;
            for (int k = i; k < j; ++k) {
                sum += f[k].frozen ? f[k].w : f[k].base;
                if (!f[k].frozen) fac += growing ? f[k].grow : f[k].shrink * f[k].base;
            }
            float space = cw - sum;
            int bad = 0;
            if (fac <= 0 || (growing ? space <= 0 : space >= 0)) {
                for (int k = i; k < j; ++k) if (!f[k].frozen) f[k].w = fmax2(fmin2(f[k].base, f[k].mx), f[k].mn);
                break;
            }
            for (int k = i; k < j; ++k) {
                if (f[k].frozen) continue;
                float part = growing ? f[k].grow / fmax2(fac, 1) : f[k].shrink * f[k].base / fac;
                float w = f[k].base + space * part, c = fmax2(fmin2(w, f[k].mx), f[k].mn);
                f[k].w = c;
                if (c > w + 0.01f || c < w - 0.01f) { f[k].frozen = 1; bad = 1; }
            }
            if (!bad) break;
        }
        float total = fixed, line_h = 0;
        int autos = 0;
        for (int k = i; k < j; ++k) {
            Box *x = f[k].b;
            layout_box(x, cw, ch, f[k].w, -1, 0, 0, 0);
            total += x->w;
            line_h = fmax2(line_h, x->h + x->m[0] + x->m[2]);
            autos += (x->st->m[1].kind == L_AUTO) + (x->st->m[3].kind == L_AUTO);
        }
        if (!st->fwrap && ch >= 0) line_h = ch;
        float free_s = cw - total, at, gap;
        spread(autos ? AL_START : (rev && st->justify <= AL_START) ? AL_END : (rev && st->justify == AL_END) ? AL_START : st->justify, free_s, cnt, &at, &gap);
        for (int k = i; k < j; ++k) {
            Box *x = f[k].b;
            int al = x->st->self ? x->st->self : st->items;
            float a = autos && free_s > 0 ? free_s / (float)autos : 0, room = line_h - x->m[0] - x->m[2];
            if ((al == AL_AUTO || al == AL_STRETCH) && x->st->h.kind != L_LEN && x->kind != B_REPLACED) stretch_to(x, cw, room);
            if (x->st->m[3].kind == L_AUTO) at += a;
            x->x = px + at + x->m[3];
            x->y = py + y + x->m[0];
            if (x->st->m[0].kind == L_AUTO && x->st->m[2].kind == L_AUTO) x->y += (room - x->h) / 2;
            else if (x->st->m[0].kind == L_AUTO || al == AL_END) x->y += room - x->h;
            else if (al == AL_CENTER) x->y += (room - x->h) / 2;
            at += x->w + x->m[1] + x->m[3] + st->gap_x + gap;
            if (x->st->m[1].kind == L_AUTO) at += a;
        }
        y += line_h + (j < n ? st->gap_y : 0);
        i = j;
    }
    return y;
}

/* ===================== Grid ===================== */

#define GRID_ROWS 400
typedef struct { Box *b; int r, c, rs, cs; } GItem;

static int grid_index(int line, int n) { return line > 0 ? line - 1 : line < 0 ? n + 1 + line : -1; }

static float grid_layout(Box *b, float cw, float ch)
{
    const Style *st = b->st;
    float px = b->p[3] + st->bw[3], py = b->p[0] + st->bw[0];
    int n, nc = 1, nr = 0;
    Box **v = flow_items(b, &n);
    Track col[GRID_TRACKS];
    memset(col, 0, sizeof(col));
    for (int i = 0; i < GRID_TRACKS; ++i) col[i].kind = 2;
    if (st->cols && st->cols->repeat_min > 0) {
        nc = (int)((cw + st->gap_x) / (st->cols->repeat_min + st->gap_x));
        if (nc < 1) nc = 1;
        if (nc > GRID_TRACKS) nc = GRID_TRACKS;
        for (int i = 0; i < nc; ++i) { col[i] = st->cols->t[0]; if (col[i].kind == 0) col[i].min_px = 0; }
    } else if (st->cols) {
        nc = st->cols->n;
        memcpy(col, st->cols->t, sizeof(Track) * (size_t)nc);
    }
    if (st->areas && st->areas->cols > nc) nc = st->areas->cols;

    GItem *g = (GItem *)ar_alloc(L->a, (size_t)(n + 1) * sizeof(GItem));
    uint16_t *occ = (uint16_t *)ar_alloc(L->a, (GRID_ROWS + 60) * sizeof(uint16_t));
    if (!st->cols && !st->areas)
        for (int i = 0; i < n; ++i) { int e = v[i]->st->col_a > 0 ? v[i]->st->col_a : 0; if (v[i]->st->col_b > e) e = v[i]->st->col_b - 1; if (e > nc && e <= GRID_TRACKS) nc = e; }
    for (int pass = 0; pass < 2; ++pass) { /* placed items first, then automatic ones */
        int cr = 0, cc = 0;
        for (int i = 0; i < n; ++i) {
            const Style *s = v[i]->st;
            int r = -1, c = -1, rs = s->row_span, cs = s->col_span;
            if (s->area && st->areas) {
                for (int y = 0; y < st->areas->rows; ++y)
                    for (int x = 0; x < st->areas->cols; ++x)
                        if (st->areas->cell[y][x] == s->area) { if (r < 0) { r = y; c = x; rs = cs = 1; } if (y - r + 1 > rs) rs = y - r + 1; if (x - c + 1 > cs) cs = x - c + 1; }
            } else {
                int a = grid_index(s->col_a, nc), e = grid_index(s->col_b, nc);
                if (a >= 0 && e > a) cs = e - a; else if (a < 0 && e >= 0) a = e - cs > 0 ? e - cs : 0;
                c = a;
                a = s->row_a > 0 ? s->row_a - 1 : -1;
                e = s->row_b > 0 ? s->row_b - 1 : -1;
                if (a >= 0 && e > a) rs = e - a;
                r = a;
            }
            if (cs > nc) cs = nc;
            if (rs > 50) rs = 50;
            if (c >= nc) c = nc - 1;
            if (c >= 0 && c + cs > nc) cs = nc - c;
            if (pass == 0 && r < 0) continue;
            if (pass == 1 && r >= 0) continue;
            uint16_t mask = (uint16_t)((1u << cs) - 1u);
            if (r < 0) {
                for (;; ) {
                    if (cr >= GRID_ROWS) { cr = GRID_ROWS - 1; break; }
                    if (c >= 0) { if (cc > c) { ++cr; } cc = c; }
                    if (cc + cs > nc) { cc = 0; ++cr; continue; }
                    int hit = 0;
                    for (int y = 0; y < rs; ++y) hit |= occ[cr + y] & (mask << cc);
                    if (!hit) break;
                    if (c >= 0) ++cr; else ++cc;
                }
                r = cr;
                if (c < 0) c = cc;
                cc = c + cs;
            } else if (c < 0) {
                for (c = 0; c + cs < nc && (occ[r < GRID_ROWS ? r : 0] & (mask << c)); ++c) {}
            }
            if (r >= GRID_ROWS) r = GRID_ROWS - 1;
            for (int y = 0; y < rs; ++y) occ[r + y] |= (uint16_t)(mask << c);
            g[i] = (GItem){ v[i], r, c, rs, cs };
            if (r + rs > nr) nr = r + rs;
        }
    }

    /* Column widths */
    float w[GRID_TRACKS] = {0}, mn[GRID_TRACKS] = {0}, mx[GRID_TRACKS] = {0}, used = st->gap_x * (float)(nc - 1), fr = 0;
    for (int i = 0; i < n; ++i) {
        edges(g[i].b, cw);
        intrinsic(g[i].b);
        if (g[i].cs == 1) {
            float lo = g[i].b->st->overflow ? 0 : g[i].b->min_w;
            mn[g[i].c] = fmax2(mn[g[i].c], lo);
            mx[g[i].c] = fmax2(mx[g[i].c], g[i].b->max_w);
        }
    }
    int autos = 0;
    for (int i = 0; i < nc; ++i) {
        if (col[i].kind == 0) w[i] = fmax2(col[i].v + col[i].pct * cw, col[i].min_px > 0 ? col[i].min_px : 0);
        else if (col[i].kind == 1) { fr += col[i].v; continue; }
        else { w[i] = fmax2(mn[i], col[i].min_px); ++autos; }
        used += w[i];
    }
    if (autos) { /* grow auto tracks from min- towards max-content */
        float want = 0, spare = cw - used;
        for (int i = 0; i < nc; ++i) if (col[i].kind == 2) want += fmax2(mx[i] - w[i], 0);
        if (spare > 0 && want > 0) { float k = fmin2(spare / want, 1); for (int i = 0; i < nc; ++i) if (col[i].kind == 2 && mx[i] > w[i]) { float a = (mx[i] - w[i]) * k; w[i] += a; used += a; } }
        if (!(fr > 0) && cw - used > 0 && (st->justify == AL_AUTO || st->justify == AL_STRETCH)) { float a = (cw - used) / (float)autos; for (int i = 0; i < nc; ++i) if (col[i].kind == 2) w[i] += a; used = cw; }
    }
    if (fr > 0) {
        uint8_t fixed[GRID_TRACKS] = {0};
        float space = cw - used, f = fr;
        for (int round = 0; round < nc; ++round) {
            int again = 0;
            for (int i = 0; i < nc; ++i) {
                if (col[i].kind != 1 || fixed[i]) continue;
                float lo = col[i].min_px >= 0 ? col[i].min_px : fmin2(mn[i], cw);
                w[i] = f > 0 && space > 0 ? space * col[i].v / fmax2(f, 1) : 0;
                if (w[i] < lo) { w[i] = lo; fixed[i] = 1; space -= lo; f -= col[i].v; again = 1; break; }
            }
            if (!again) break;
        }
        used = cw;
    }
    float cx[GRID_TRACKS + 1], at, gap;
    spread(st->justify, cw - used, nc, &at, &gap);
    for (int i = 0; i < nc; ++i) { cx[i] = at; at += w[i] + st->gap_x + gap; }

    /* Rows */
    float *rh = (float *)ar_alloc(L->a, (size_t)(nr + 1) * 2 * sizeof(float)), *ry = rh + nr + 1;
    for (int r = 0; r < nr; ++r)
        if (st->rows && r < st->rows->n && st->rows->t[r].kind == 0) rh[r] = st->rows->t[r].v + (ch >= 0 ? st->rows->t[r].pct * ch : 0);
    for (int i = 0; i < n; ++i) {
        Box *x = g[i].b;
        float ww = (st->gap_x + gap) * (float)(g[i].cs - 1);
        for (int k = 0; k < g[i].cs; ++k) ww += w[g[i].c + k];
        int js = x->st->justify_self ? x->st->justify_self : st->justify_items;
        float fw = x->kind == B_REPLACED ? -1 : css_width(x, ww), avail = ww - x->m[1] - x->m[3];
        int mauto = x->st->m[1].kind == L_AUTO || x->st->m[3].kind == L_AUTO;
        if (fw < 0 && x->kind != B_REPLACED) fw = ((js == AL_AUTO || js == AL_STRETCH) && !mauto && x->st->display != D_TABLE) ? avail : shrink_to_fit(x, ww);
        if (x->kind != B_REPLACED) fw = clamp_w(x, fw, ww);
        layout_box(x, ww, -1, fw, -1, 0, 0, 0);
        float spare = avail - x->w;
        x->x = px + cx[g[i].c] + x->m[3];
        if (x->st->m[1].kind == L_AUTO && x->st->m[3].kind == L_AUTO) x->x += spare / 2;
        else if (x->st->m[3].kind == L_AUTO || js == AL_END) x->x += spare;
        else if (js == AL_CENTER) x->x += spare / 2;
        if (g[i].rs == 1) rh[g[i].r] = fmax2(rh[g[i].r], x->h + x->m[0] + x->m[2]);
    }
    for (int i = 0; i < n; ++i) {
        if (g[i].rs == 1) continue;
        float have = st->gap_y * (float)(g[i].rs - 1), need = g[i].b->h + g[i].b->m[0] + g[i].b->m[2];
        for (int k = 0; k < g[i].rs; ++k) have += rh[g[i].r + k];
        if (need > have) { /* give the rest to a flexible row if there is one */
            int k = g[i].r + g[i].rs - 1;
            for (int q = g[i].r; q < g[i].r + g[i].rs; ++q) if (st->rows && q < st->rows->n && st->rows->t[q].kind == 1) k = q;
            rh[k] += need - have;
        }
    }
    float y = 0;
    for (int r = 0; r < nr; ++r) { ry[r] = y; y += rh[r] + (r + 1 < nr ? st->gap_y : 0); }
    if (ch > y && nr) { /* fr rows, or one stretched row */
        int k = -1;
        for (int r = 0; r < nr; ++r) if (st->rows && r < st->rows->n && st->rows->t[r].kind == 1) k = r;
        if (k < 0 && nr == 1) k = 0;
        if (k >= 0) { rh[k] += ch - y; for (int r = k + 1; r < nr; ++r) ry[r] += ch - y; y = ch; }
    }
    for (int i = 0; i < n; ++i) {
        Box *x = g[i].b;
        float h = st->gap_y * (float)(g[i].rs - 1);
        for (int k = 0; k < g[i].rs; ++k) h += rh[g[i].r + k];
        float room = h - x->m[0] - x->m[2];
        int al = x->st->self ? x->st->self : st->items;
        if ((al == AL_AUTO || al == AL_STRETCH) && x->st->h.kind != L_LEN && x->kind != B_REPLACED) stretch_to(x, x->w, room);
        x->y = py + ry[g[i].r] + x->m[0];
        if (al == AL_CENTER) x->y += (room - x->h) / 2;
        else if (al == AL_END) x->y += room - x->h;
    }
    return y;
}

/* ===================== One box ===================== */

/* fw/fh: forced border-box size or -1. bfc: context b takes part in, or NULL for a new one;
 * bx/by: border-box position of b within bfc. Margins must be up to date (edges()). */
static void layout_box(Box *b, float cbw, float cbh, float fw, float fh, Bfc *bfc, float bx, float by)
{
    const Style *st = b->st;
    if (++g_steps > 4000000) return;
    if (!bfc && b->laid && b->key_w == cbw && b->key_ch == cbh && b->key_fw == fw && b->key_fh == fh) {
        b->h = b->nat_h;
        shift_content(b, -b->shift);
        b->shift = 0;
        return;
    }
    if (b->kind == B_REPLACED) {
        float w, h;
        replaced_size(b, cbw, cbh, &w, &h);
        b->w = fw >= 0 ? fw : w + edge_w(b);
        b->h = fh >= 0 ? fh : h + edge_h(b);
        if (fw >= 0 && fh < 0 && w > 0 && h > 0 && st->h.kind != L_LEN && !is_control(b->node)) b->h = (fw - edge_w(b)) * h / w + edge_h(b);
        b->nat_h = b->h;
        b->cmb = b->m[2];
        return;
    }
    b->w = fw >= 0 ? fw : clamp_w(b, cbw - b->m[1] - b->m[3], cbw);
    b->shift = 0;
    float cw = fmax2(b->w - edge_w(b), 0), eh = edge_h(b), h;

    float want = fh >= 0 ? fh : css_height(b, cbh);
    int table = st->display == D_TABLE || st->display == D_INLINE_TABLE;
    if (st->overflow == OV_SCROLL && fh < 0) want = -1; /* no nested scrolling: show everything */
    float ch = want >= 0 ? fmax2(want - eh, 0) : -1;

    Bfc own = {0};
    Bfc *f = bfc && !is_bfc(b) ? bfc : &own;
    float ox = f == bfc ? bx + b->p[3] + st->bw[3] : 0, oy = f == bfc ? by + b->p[0] + st->bw[0] : 0;
    b->cmb = 0;
    if (table) h = table_layout(b, cw);
    else if (st->display == D_FLEX || st->display == D_INLINE_FLEX) h = flex_layout(b, cw, ch);
    else if (st->display == D_GRID) h = grid_layout(b, cw, ch);
    else if (b->inl_ctx) h = inline_layout(b, cw, f, ox, oy);
    else h = block_layout(b, cw, ch, f, ox, oy);
    if (f == &own) h = fmax2(h, clear_y(&own, FL_BOTH, 0));

    b->h = h + eh;
    if (st->aspect > 0 && want < 0) b->h = fmax2(b->h, b->w / st->aspect);
    if (want >= 0 && !(table && b->h > want)) b->h = want;
    if (fh < 0) {
        if (definite(&st->max_h, cbh) && st->overflow != OV_SCROLL) b->h = fmin2(b->h, res(&st->max_h, cbh) + (st->border_box ? 0 : eh));
        if (definite(&st->min_h, cbh)) {
            float m = res(&st->min_h, cbh) + (st->border_box ? 0 : eh);
            if (b->h < m) {
                if (st->display == D_FLEX || st->display == D_GRID) { /* children may align or grow into it */
                    if (st->display == D_FLEX) (void)flex_layout(b, cw, m - eh); else (void)grid_layout(b, cw, m - eh);
                }
                b->h = m;
            }
        }
    }
    b->cmb = collapse(b->m[2], b->cmb);
    b->vis_clip = st->overflow == OV_HIDDEN;
    if (b->marker) { b->mark_base = baseline_of(b, 0); if (b->mark_base < 0) b->mark_base = b->p[0] + st->font_px; }
    b->nat_h = b->h;
    b->key_w = cbw; b->key_ch = cbh; b->key_fw = fw; b->key_fh = fh;
    b->laid = 1;
}

/* ===================== Positioned boxes and extents ===================== */

static void finish(Box *b)
{
    b->vy0 = 0;
    b->vy1 = b->h;
    if (is_abs(b)) {
        /* Containing block: nearest positioned ancestor, else the page */
        Box *cb = b->parent;
        float dx = 0, dy = 0;
        while (cb->parent && !(cb->st->position && cb->kind == B_BLOCK && b->st->position != POS_FIXED)) { dx += cb->x; dy += cb->y; cb = cb->parent; }
        const Style *s = b->st;
        float bl = cb->st->bw[3], bt = cb->st->bw[0], cw = cb->w - bl - cb->st->bw[1], ch = cb->h - bt - cb->st->bw[2];
        if (!cb->parent && b->st->position == POS_FIXED) ch = L->vh;
        edges(b, cw);
        const Len *in = s->inset;
        int l = in[3].kind == L_LEN, r = in[1].kind == L_LEN, t = in[0].kind == L_LEN, o = in[2].kind == L_LEN;
        float w = b->kind == B_REPLACED ? -1 : css_width(b, cw), h = css_height(b, ch), sx = b->x, sy = b->y;
        if (w < 0 && b->kind != B_REPLACED) {
            if (l && r) w = cw - res(&in[3], cw) - res(&in[1], cw) - b->m[1] - b->m[3];
            else w = shrink_to_fit(b, cw - (l ? res(&in[3], cw) : r ? res(&in[1], cw) : 0));
        }
        if (h < 0 && t && o && b->kind != B_REPLACED) h = fmax2(ch - res(&in[0], ch) - res(&in[2], ch) - b->m[0] - b->m[2], 0);
        if (b->kind != B_REPLACED) w = clamp_w(b, w, cw);
        layout_box(b, cw, ch, w, h, 0, 0, 0);
        float x, y;
        if (l && r && s->m[1].kind == L_AUTO && s->m[3].kind == L_AUTO) x = bl + res(&in[3], cw) + (cw - res(&in[3], cw) - res(&in[1], cw) - b->w) / 2;
        else if (l) x = bl + res(&in[3], cw) + b->m[3];
        else if (r) x = bl + cw - res(&in[1], cw) - b->w - b->m[1];
        else x = sx + dx + b->m[3];
        if (t && o && s->m[0].kind == L_AUTO && s->m[2].kind == L_AUTO) y = bt + res(&in[0], ch) + (ch - res(&in[0], ch) - res(&in[2], ch) - b->h) / 2;
        else if (t) y = bt + res(&in[0], ch) + b->m[0];
        else if (o) y = bt + ch - res(&in[2], ch) - b->h - b->m[2];
        else y = sy + dy + b->m[0];
        b->x = x - dx;
        b->y = y - dy;
        b->vy1 = b->h;
    } else if (b->st->position == POS_RELATIVE && b->kind != B_TEXT && b->kind != B_BREAK && b->kind != B_INLINE) {
        const Len *in = b->st->inset;
        float pw = b->parent ? b->parent->w : 0;
        float dx = in[3].kind == L_LEN ? res(&in[3], pw) : in[1].kind == L_LEN ? -res(&in[1], pw) : 0;
        float dy = in[0].kind == L_LEN ? in[0].px : in[2].kind == L_LEN ? -in[2].px : 0;
        if (b->st->sticky) dx = dy = 0;
        b->x += dx;
        b->y += dy;
        if (b->atom) for (Box *p = b->parent; p; p = p->parent) if (p->inl_ctx) { for (Frag *f = p->frags; f; f = f->next) if (f->box == b && !f->t) { f->x += dx; f->y += dy; } break; }
    }
    if (b->kind == B_TEXT || b->kind == B_BREAK) return;
    if (b->st->tx.px != 0 || b->st->tx.pct != 0 || b->st->ty.px != 0 || b->st->ty.pct != 0) {
        float dx = b->st->tx.px + b->st->tx.pct * b->w, dy = b->st->ty.px + b->st->ty.pct * b->h;
        if (b->kind != B_INLINE) { b->x += dx; b->y += dy; }
        if (b->atom) for (Box *p = b->parent; p; p = p->parent) if (p->inl_ctx) { for (Frag *f = p->frags; f; f = f->next) if (f->box == b && !f->t) { f->x += dx; f->y += dy; } break; }
    }
    for (Frag *f = b->frags; f; f = f->next) { b->vy0 = fmin2(b->vy0, f->y); b->vy1 = fmax2(b->vy1, f->y + f->h); }
    for (Box *x = b->first; x; x = x->next) {
        finish(x);
        if (x->kind == B_TEXT || x->kind == B_BREAK) continue;
        b->vy0 = fmin2(b->vy0, x->y + x->vy0);
        b->vy1 = fmax2(b->vy1, x->y + x->vy1);
    }
}

Box *layout_page(LayoutCtx *c)
{
    L = c;
    g_steps = 0;
    Style *st = css_anon(c->a, c->doc->root->style, D_BLOCK);
    Box *root = new_box(B_BLOCK, c->doc->root, st);
    build(root, c->doc->root);
    normalize(root);
    layout_box(root, c->vw, c->vh, c->vw, -1, 0, 0, 0);
    if (root->h < c->vh) root->h = c->vh;
    finish(root);
    return root;
}
