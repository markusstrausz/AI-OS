#include "web.h"
#include "colors.h"

const char *(*g_css_import)(const char *url, size_t *len) = 0;
int g_js_on = 1;

/* --- Properties --- */
#define PROPS(X) \
    X(align_content) X(align_items) X(align_self) X(all) X(aspect_ratio) X(background) X(background_color) X(background_image) \
    X(background_position) X(background_repeat) X(background_size) X(border) X(border_bottom) X(border_bottom_color) \
    X(border_bottom_style) X(border_bottom_width) X(border_collapse) X(border_color) X(border_left) X(border_left_color) \
    X(border_left_style) X(border_left_width) X(border_radius) X(border_right) X(border_right_color) X(border_right_style) \
    X(border_right_width) X(border_spacing) X(border_style) X(border_top) X(border_top_color) X(border_top_style) \
    X(border_top_width) X(border_width) X(bottom) X(box_sizing) X(clear) X(clip) X(clip_path) X(color) X(column_gap) X(content) \
    X(display) X(flex) X(flex_basis) X(flex_direction) X(flex_flow) X(flex_grow) X(flex_shrink) X(flex_wrap) X(float) X(font) \
    X(font_family) X(font_size) X(font_style) X(font_weight) X(gap) X(grid) X(grid_area) X(grid_column) X(grid_column_end) \
    X(grid_column_gap) X(grid_column_start) X(grid_gap) X(grid_row) X(grid_row_end) X(grid_row_gap) X(grid_row_start) \
    X(grid_template) X(grid_template_areas) X(grid_template_columns) X(grid_template_rows) X(height) X(inset) \
    X(inset_inline_end) X(inset_inline_start) X(justify_content) X(justify_items) X(justify_self) X(left) X(letter_spacing) \
    X(line_height) X(list_style) X(list_style_type) X(margin) X(margin_block) X(margin_block_end) X(margin_block_start) \
    X(margin_bottom) X(margin_inline) X(margin_inline_end) X(margin_inline_start) X(margin_left) X(margin_right) X(margin_top) \
    X(max_height) X(max_width) X(min_height) X(min_width) X(opacity) X(order) X(overflow) X(overflow_wrap) X(overflow_x) \
    X(overflow_y) X(padding) X(padding_block) X(padding_block_end) X(padding_block_start) X(padding_bottom) X(padding_inline) \
    X(padding_inline_end) X(padding_inline_start) X(padding_left) X(padding_right) X(padding_top) X(place_content) X(place_items) \
    X(place_self) X(position) X(right) X(row_gap) X(text_align) X(text_decoration) X(text_decoration_line) X(text_indent) \
    X(text_transform) X(top) X(vertical_align) X(visibility) X(white_space) X(width) X(word_break) X(word_wrap) X(z_index) \
    X(border_inline) X(border_block) X(border_inline_start) X(border_inline_end) X(border_block_start) X(border_block_end) \
    X(border_top_left_radius) X(box_shadow) X(text_shadow) X(transform) X(translate) X(mask) X(mask_image) X(mask_size) X(mask_position) \
    X(mask_repeat) X(_webkit_mask) X(_webkit_mask_image) X(_webkit_mask_size) X(_webkit_mask_position) X(_webkit_mask_repeat) \
    X(_webkit_box_shadow) X(_webkit_transform) \
    X(fill) X(stroke) X(stroke_width) X(fill_opacity) X(stroke_opacity) X(fill_rule) X(clip_rule) X(stroke_linecap) X(stroke_linejoin) \
    X(stroke_miterlimit) X(stroke_dasharray) X(stroke_dashoffset) X(stop_color) X(stop_opacity) X(text_anchor)
enum { P_NONE = 0,
#define X(p) P_##p,
PROPS(X)
#undef X
P_CUSTOM, P_COUNT };
static const char *const PROP_NAMES[] = { "",
#define X(p) #p,
PROPS(X)
#undef X
};
#define SVG_ATTR(p) ((p) >= P_fill || (p) == P_color || (p) == P_opacity || (p) == P_display || (p) == P_visibility || (p) == P_clip_path || \
                     (p) == P_font_family || (p) == P_font_weight || (p) == P_font_style || (p) == P_font_size)
#define PH 1024
static uint16_t g_prop_tab[PH];
static uint32_t g_prop_h[P_COUNT];

static void props_init(void)
{
    if (g_prop_h[1]) return;
    for (int i = 1; i < P_CUSTOM; ++i) {
        char t[40];
        size_t n = 0;
        for (const char *p = PROP_NAMES[i]; *p; ++p) t[n++] = *p == '_' ? '-' : *p;
        uint32_t h = g_prop_h[i] = hash_n(t, n), s = h % PH;
        while (g_prop_tab[s]) s = (s + 1) % PH;
        g_prop_tab[s] = (uint16_t)i;
    }
}
static int prop_find(uint32_t h)
{
    for (uint32_t s = h % PH; g_prop_tab[s]; s = (s + 1) % PH) if (g_prop_h[g_prop_tab[s]] == h) return g_prop_tab[s];
    return P_NONE;
}

/* --- Data --- */
typedef struct Decl { struct Decl *next; uint16_t prop; uint8_t important; uint32_t h; const char *v; } Decl;

typedef struct AttrSel { struct AttrSel *next; const char *name, *value; char op; uint8_t nocase; } AttrSel;
typedef struct Sel Sel;
typedef struct Pseudo { struct Pseudo *next; uint8_t kind; int a, b; Sel *list; } Pseudo;
typedef struct Comp {
    struct Comp *left;      /* next compound to the left */
    char     comb;          /* how it relates to left: ' ' '>' '+' '~' */
    uint8_t  n_cls;
    uint32_t tag_h, id_h, cls[8];
    AttrSel *attrs;
    Pseudo  *pseudo;
} Comp;
struct Sel {
    Sel     *next;          /* selector list, or bucket chain */
    Comp    *right;
    uint32_t spec;
    uint8_t  el;            /* 0 element, 1 ::before, 2 ::after, 255 never */
    uint8_t  origin;
    int      order;
    Decl    *decls;
};
enum { PS_NEVER, PS_ROOT, PS_FIRST, PS_LAST, PS_NTH, PS_NTH_LAST, PS_FIRST_T, PS_LAST_T, PS_NTH_T, PS_NTH_LAST_T, PS_ONLY, PS_ONLY_T,
       PS_NOT, PS_IS, PS_WHERE, PS_HAS, PS_LINK, PS_CHECKED, PS_DISABLED, PS_ENABLED, PS_EMPTY, PS_TRUE };

#define BUCKETS 2048
struct Sheet {
    Arena *a;
    Arena *sa;                       /* computed styles */
    float  vw, vh, root_px, zoom;
    FontFace *faces;
    int    order, depth;
    Sel   *bucket[BUCKETS];
    Sel   *any;
};

/* --- Scanning helpers --- */
static const char *skip_ws(const char *p, const char *e) { while (p < e && is_ws(*p)) ++p; return p; }

static const char *skip_str(const char *p, const char *e)
{
    char q = *p++;
    while (p < e && *p != q) { if (*p == '\\' && p + 1 < e) ++p; ++p; }
    return p < e ? p + 1 : e;
}

/* Finds one of stop at nesting level 0; brackets, strings and url() are skipped */
static const char *scan_to(const char *p, const char *e, const char *stop)
{
    int depth = 0;
    while (p < e) {
        char c = *p;
        if (depth == 0 && strchr(stop, c)) return p;
        if (c == '"' || c == '\'') { p = skip_str(p, e); continue; }
        if (c == '\\' && p + 1 < e) { p += 2; continue; }
        if (c == '(' || c == '[' || c == '{') ++depth;
        else if ((c == ')' || c == ']' || c == '}') && depth > 0) --depth;
        ++p;
    }
    return e;
}

static char *trimmed(Arena *a, const char *p, const char *e)
{
    p = skip_ws(p, e);
    while (e > p && is_ws(e[-1])) --e;
    return ar_strn(a, p, (size_t)(e - p));
}

static int is_ident(int c) { return is_alnum(c) || c == '-' || c == '_' || (uint8_t)c >= 0x80 || c == '\\'; }

/* Identifier with escapes resolved; returns its length in out */
static size_t ident(const char **pp, const char *e, char *out, size_t cap)
{
    const char *p = *pp;
    size_t n = 0;
    while (p < e && is_ident(*p)) {
        if (*p == '\\' && p + 1 < e) {
            ++p;
            int hexd = 0;
            uint32_t v = 0;
            while (p < e && hexd < 6 && (is_digit(*p) || (lc(*p) >= 'a' && lc(*p) <= 'f'))) {
                v = v * 16 + (uint32_t)(is_digit(*p) ? *p - '0' : lc(*p) - 'a' + 10);
                ++p; ++hexd;
            }
            if (hexd) {
                Buf b = {0};
                if (p < e && is_ws(*p)) ++p;
                buf_utf8(&b, v);
                for (size_t i = 0; i < b.len && n + 1 < cap; ++i) out[n++] = b.p[i];
                buf_free(&b);
                continue;
            }
        }
        if (n + 1 < cap) out[n++] = *p;
        ++p;
    }
    out[n] = '\0';
    *pp = p;
    return n;
}

/* --- Selectors --- */
static Sel *parse_selectors(Sheet *s, const char *p, const char *e, int depth);

static void parse_nth(const char *p, const char *e, int *a, int *b)
{
    char t[64];
    size_t n = 0;
    for (; p < e && n + 1 < sizeof(t); ++p) {
        if (istarts(p, " of ")) break;
        if (!is_ws(*p)) t[n++] = (char)lc(*p);
    }
    t[n] = '\0';
    if (!strcmp(t, "odd"))  { *a = 2; *b = 1; return; }
    if (!strcmp(t, "even")) { *a = 2; *b = 0; return; }
    char *x = strchr(t, 'n');
    if (!x) { *a = 0; *b = atoi(t[0] == '+' ? t + 1 : t); return; }
    *b = x[1] ? atoi(x[1] == '+' ? x + 2 : x + 1) : 0;
    *x = '\0';
    *a = (!t[0] || !strcmp(t, "+")) ? 1 : !strcmp(t, "-") ? -1 : atoi(t[0] == '+' ? t + 1 : t);
}

static uint32_t max_spec(const Sel *l) { uint32_t m = 0; for (; l; l = l->next) if (l->spec > m) m = l->spec; return m; }

static Sel *parse_one(Sheet *s, const char *p, const char *e, int depth)
{
    Sel *sel = (Sel *)ar_alloc(s->a, sizeof(Sel));
    Comp *c = 0;
    char comb = 0, t[256];
    p = skip_ws(p, e);
    while (p < e) {
        const char *q = skip_ws(p, e);
        if (q == e) break;
        if (*q == '>' || *q == '+' || *q == '~') { comb = *q; p = skip_ws(q + 1, e); if (p == e) return 0; }
        else if (q > p && c) { comb = ' '; p = q; }
        if (!c || comb) {
            Comp *n = (Comp *)ar_alloc(s->a, sizeof(Comp));
            n->left = c;
            n->comb = c ? comb : (comb ? comb : 0);
            if (!c && comb && depth == 0) return 0;
            c = n;
            comb = 0;
        }
        if (*p == '*') { ++p; if (p < e && *p == '|') ++p; continue; }
        if (*p == '.') {
            ++p;
            size_t n = ident(&p, e, t, sizeof(t));
            if (!n) return 0;
            if (c->n_cls < 8) c->cls[c->n_cls++] = hash_n(t, n);
            sel->spec += 1u << 10;
        } else if (*p == '#') {
            ++p;
            size_t n = ident(&p, e, t, sizeof(t));
            if (!n) return 0;
            c->id_h = hash_n(t, n);
            sel->spec += 1u << 20;
        } else if (*p == '[') {
            const char *end = scan_to(p + 1, e, "]");
            AttrSel *x = (AttrSel *)ar_alloc(s->a, sizeof(AttrSel));
            p = skip_ws(p + 1, end);
            size_t n = ident(&p, end, t, sizeof(t));
            for (size_t i = 0; i < n; ++i) t[i] = (char)lc(t[i]);
            x->name = ar_strn(s->a, t, n);
            x->value = "";
            p = skip_ws(p, end);
            if (p < end) {
                x->op = *p == '=' ? '=' : *p;
                p += *p == '=' ? 1 : 2;
                p = skip_ws(p < end ? p : end, end);
                if (p < end && (*p == '"' || *p == '\'')) {
                    const char *q2 = skip_str(p, end);
                    x->value = ar_strn(s->a, p + 1, (size_t)(q2 - p - 2 > 0 ? q2 - p - 2 : 0));
                    p = skip_ws(q2, end);
                    if (p < end && lc(*p) == 'i') x->nocase = 1;
                } else {
                    n = ident(&p, end, t, sizeof(t));
                    x->value = ar_strn(s->a, t, n);
                }
            }
            x->next = c->attrs;
            c->attrs = x;
            sel->spec += 1u << 10;
            p = end < e ? end + 1 : e;
        } else if (*p == ':') {
            int elem = (p + 1 < e && p[1] == ':');
            p += elem ? 2 : 1;
            size_t n = ident(&p, e, t, sizeof(t));
            if (!n) return 0;
            for (size_t i = 0; i < n; ++i) t[i] = (char)lc(t[i]);
            const char *as = 0, *ae = 0;
            if (p < e && *p == '(') { as = p + 1; ae = scan_to(as, e, ")"); p = ae < e ? ae + 1 : e; }
            if (!strcmp(t, "before")) { sel->el = 1; sel->spec += 1; continue; }
            if (!strcmp(t, "after"))  { sel->el = 2; sel->spec += 1; continue; }
            if (elem) { sel->el = 255; continue; }
            Pseudo *x = (Pseudo *)ar_alloc(s->a, sizeof(Pseudo));
            static const struct { const char *n; uint8_t k; } plain[] = {
                { "root", PS_ROOT }, { "first-child", PS_FIRST }, { "last-child", PS_LAST }, { "first-of-type", PS_FIRST_T },
                { "last-of-type", PS_LAST_T }, { "only-child", PS_ONLY }, { "only-of-type", PS_ONLY_T }, { "link", PS_LINK },
                { "any-link", PS_LINK }, { "checked", PS_CHECKED }, { "disabled", PS_DISABLED }, { "enabled", PS_ENABLED },
                { "empty", PS_EMPTY }, { "defined", PS_TRUE }, { "read-write", PS_TRUE }, { "scope", PS_ROOT } };
            for (size_t i = 0; i < sizeof(plain) / sizeof(plain[0]); ++i) if (!strcmp(t, plain[i].n)) x->kind = plain[i].k;
            if (as) {
                if (!strcmp(t, "nth-child")) x->kind = PS_NTH;
                else if (!strcmp(t, "nth-last-child")) x->kind = PS_NTH_LAST;
                else if (!strcmp(t, "nth-of-type")) x->kind = PS_NTH_T;
                else if (!strcmp(t, "nth-last-of-type")) x->kind = PS_NTH_LAST_T;
                else if (!strcmp(t, "not")) x->kind = PS_NOT;
                else if (!strcmp(t, "is") || !strcmp(t, "matches") || !strcmp(t, "-webkit-any")) x->kind = PS_IS;
                else if (!strcmp(t, "where")) x->kind = PS_WHERE;
                else if (!strcmp(t, "has")) x->kind = PS_HAS;
                if (x->kind >= PS_NTH && x->kind <= PS_NTH_LAST_T) parse_nth(as, ae, &x->a, &x->b);
                if (x->kind >= PS_NOT && x->kind <= PS_HAS) {
                    if (depth > 6) return 0;
                    x->list = parse_selectors(s, as, ae, depth + 1);
                    if (x->kind != PS_WHERE) sel->spec += max_spec(x->list);
                }
            }
            if (!(x->kind >= PS_NOT && x->kind <= PS_HAS)) sel->spec += 1u << 10;
            x->next = c->pseudo;
            c->pseudo = x;
        } else if (is_ident(*p)) {
            size_t n = ident(&p, e, t, sizeof(t));
            if (p < e && *p == '|') { ++p; continue; }
            c->tag_h = hash_lc(t, n);
            sel->spec += 1;
        } else {
            return 0;
        }
    }
    if (!c) return 0;
    sel->right = c;
    return sel;
}

static Sel *parse_selectors(Sheet *s, const char *p, const char *e, int depth)
{
    Sel *head = 0, **tail = &head;
    while (p < e) {
        const char *q = scan_to(p, e, ",");
        Sel *x = parse_one(s, p, q, depth);
        if (x) { *tail = x; tail = &x->next; }
        else if (depth == 0) return 0; /* one bad selector invalidates the rule */
        p = q < e ? q + 1 : e;
    }
    return head;
}

static const Node *prev_el(const Node *n) { do n = n->prev; while (n && n->is_text); return n; }
static const Node *next_el(const Node *n) { do n = n->next; while (n && n->is_text); return n; }

static int sibling_index(const Node *n, int last, int same_type)
{
    int i = 1;
    for (const Node *x = last ? next_el(n) : prev_el(n); x; x = last ? next_el(x) : prev_el(x))
        if (!same_type || x->name_h == n->name_h) ++i;
    return i;
}

static int nth_ok(int i, int a, int b)
{
    if (a == 0) return i == b;
    int d = i - b;
    return d % a == 0 && d / a >= 0;
}

static int match_comp(const Comp *c, const Node *n);

static int match_sel(const Comp *c, const Node *n)
{
    if (!match_comp(c, n)) return 0;
    const Comp *l = c->left;
    if (!l) return 1;
    if (c->comb == '>') return n->parent && match_sel(l, n->parent);
    if (c->comb == '+') { const Node *x = prev_el(n); return x && match_sel(l, x); }
    if (c->comb == '~') { for (const Node *x = prev_el(n); x; x = prev_el(x)) if (match_sel(l, x)) return 1; return 0; }
    for (const Node *x = n->parent; x; x = x->parent) if (match_sel(l, x)) return 1;
    return 0;
}

static int match_has(const Sel *l, const Node *n)
{
    for (; l; l = l->next) {
        const Comp *first = l->right;
        while (first->left) first = first->left;
        int budget = 2000;
        if (first->comb == '+') { const Node *x = next_el(n); if (x && match_sel(l->right, x)) return 1; continue; }
        for (const Node *x = n->first; x && budget--; x = node_next(x, n)) {
            if (x->is_text || (first->comb == '>' && !l->right->left && x->parent != n)) continue;
            if (match_sel(l->right, x)) return 1;
        }
    }
    return 0;
}

static int match_any(const Sel *l, const Node *n)
{
    for (; l; l = l->next) if (l->el == 0 && match_sel(l->right, n)) return 1;
    return 0;
}

static int match_comp(const Comp *c, const Node *n)
{
    if (c->tag_h && c->tag_h != n->name_h) return 0;
    if (c->id_h && c->id_h != n->id_h) return 0;
    for (int i = 0; i < c->n_cls; ++i) {
        int hit = 0;
        for (int k = 0; k < n->n_cls && !hit; ++k) hit = n->cls_h[k] == c->cls[i];
        if (!hit) return 0;
    }
    for (const AttrSel *x = c->attrs; x; x = x->next) {
        const char *v = attr(n, x->name);
        if (!v) return 0;
        size_t vl = strlen(v), l = strlen(x->value);
        int (*eq)(const char *, const char *, size_t) = x->nocase ? ieqn : 0;
#define EQN(p, q, k) (eq ? eq(p, q, k) : !strncmp(p, q, k))
        int ok = 1;
        switch (x->op) {
            case '=': ok = vl == l && EQN(v, x->value, l); break;
            case '^': ok = l && vl >= l && EQN(v, x->value, l); break;
            case '$': ok = l && vl >= l && EQN(v + vl - l, x->value, l); break;
            case '|': ok = vl >= l && EQN(v, x->value, l) && (vl == l || v[l] == '-'); break;
            case '*': ok = 0; for (size_t i = 0; l && i + l <= vl && !ok; ++i) ok = EQN(v + i, x->value, l); break;
            case '~': ok = 0;
                for (const char *p = v; *p && l && !ok; ) {
                    while (is_ws(*p)) ++p;
                    const char *q = p;
                    while (*q && !is_ws(*q)) ++q;
                    ok = (size_t)(q - p) == l && EQN(p, x->value, l);
                    p = q;
                }
                break;
            default: break;
        }
        if (!ok) return 0;
    }
    for (const Pseudo *x = c->pseudo; x; x = x->next) {
        int ok = 0;
        switch (x->kind) {
            case PS_ROOT:  ok = !n->parent; break;
            case PS_FIRST: ok = !prev_el(n); break;
            case PS_LAST:  ok = !next_el(n); break;
            case PS_ONLY:  ok = !prev_el(n) && !next_el(n); break;
            case PS_FIRST_T: ok = sibling_index(n, 0, 1) == 1; break;
            case PS_LAST_T:  ok = sibling_index(n, 1, 1) == 1; break;
            case PS_ONLY_T:  ok = sibling_index(n, 0, 1) == 1 && sibling_index(n, 1, 1) == 1; break;
            case PS_NTH:        ok = nth_ok(sibling_index(n, 0, 0), x->a, x->b); break;
            case PS_NTH_LAST:   ok = nth_ok(sibling_index(n, 1, 0), x->a, x->b); break;
            case PS_NTH_T:      ok = nth_ok(sibling_index(n, 0, 1), x->a, x->b); break;
            case PS_NTH_LAST_T: ok = nth_ok(sibling_index(n, 1, 1), x->a, x->b); break;
            case PS_NOT:   ok = !match_any(x->list, n); break;
            case PS_IS: case PS_WHERE: ok = match_any(x->list, n); break;
            case PS_HAS:   ok = match_has(x->list, n); break;
            case PS_LINK:  ok = (n->tag == T_a || n->tag == T_area) && attr(n, "href"); break;
            case PS_CHECKED:  ok = n->tag == T_input && attr(n, "checked"); break;
            case PS_DISABLED: ok = attr(n, "disabled") != 0; break;
            case PS_ENABLED:  ok = is_control(n) && !attr(n, "disabled"); break;
            case PS_EMPTY: ok = !n->first; break;
            case PS_TRUE:  ok = 1; break;
            default: break;
        }
        if (!ok) return 0;
    }
    return 1;
}

/* --- Declarations --- */
static Decl *parse_decls(Arena *a, const char *p, const char *e)
{
    Decl *head = 0, **tail = &head;
    char t[128];
    while (p < e) {
        while (p < e && (is_ws(*p) || *p == ';' || *p == '}')) ++p;
        const char *start = p;
        const char *stop = scan_to(p, e, ";{");
        if (stop < e && *stop == '{') { /* nested rule: not supported, skip it */
            const char *c = start;
            while (c < stop && !(*c == ':' && c + 1 < stop && (is_ws(c[1]) || c[1] == '{'))) ++c;
            if (c == stop) c = 0;
            if (!c) { stop = scan_to(stop + 1, e, "}"); p = stop < e ? stop + 1 : e; continue; }
            stop = scan_to(scan_to(stop + 1, e, "}"), e, ";");
        }
        size_t n = ident(&p, stop, t, sizeof(t));
        p = skip_ws(p, stop);
        if (n && p < stop && *p == ':') {
            const char *ve = stop;
            ++p;
            while (ve > p && is_ws(ve[-1])) --ve;
            int imp = 0;
            if (ve - p >= 10 && ieqn(ve - 9, "important", 9)) {
                const char *x = ve - 9;
                while (x > p && is_ws(x[-1])) --x;
                if (x > p && x[-1] == '!') { imp = 1; ve = x - 1; }
            }
            int custom = n > 2 && t[0] == '-' && t[1] == '-';
            uint32_t h = custom ? hash_n(t, n) : hash_lc(t, n);
            int prop = custom ? P_CUSTOM : prop_find(h);
            if (prop) {
                Decl *d = (Decl *)ar_alloc(a, sizeof(Decl));
                d->prop = (uint16_t)prop;
                d->important = (uint8_t)imp;
                d->h = h;
                d->v = trimmed(a, p, ve);
                *tail = d;
                tail = &d->next;
            }
        }
        p = stop < e ? stop + 1 : e;
    }
    return head;
}

/* --- Values --- */
typedef struct { Sheet *s; Style *st; const Style *parent; float em; } Ctx;

typedef struct { float px, pct, num; int is_num, ok; } Calc;

static int unit_len(Ctx *c, double v, const char *u, size_t n, float *px, float *pct)
{
    float f = (float)v;
    *px = *pct = 0;
    if (n == 1 && *u == '%') { *pct = f / 100.0f; return 1; }
    char t[8];
    if (n == 0 || n >= sizeof(t)) return 0;
    for (size_t i = 0; i < n; ++i) t[i] = (char)lc(u[i]);
    t[n] = '\0';
    static const struct { const char *u; float k; uint8_t rel; } U[] = {
        { "px", 1, 0 }, { "em", 1, 1 }, { "rem", 1, 2 }, { "pt", 1.3333333f, 0 }, { "vw", 0.01f, 3 }, { "vh", 0.01f, 4 },
        { "ex", 0.5f, 1 }, { "ch", 0.55f, 1 }, { "cm", 37.795f, 0 }, { "mm", 3.7795f, 0 }, { "in", 96, 0 }, { "pc", 16, 0 },
        { "dvh", 0.01f, 4 }, { "svh", 0.01f, 4 }, { "lvh", 0.01f, 4 }, { "dvw", 0.01f, 3 }, { "vmin", 0.01f, 5 }, { "vmax", 0.01f, 3 },
        { "svw", 0.01f, 3 }, { "cqw", 0.01f, 3 }, { "lh", 1.4f, 1 }, { "rlh", 1.5f, 2 } };
    for (size_t i = 0; i < sizeof(U) / sizeof(U[0]); ++i) {
        if (strcmp(t, U[i].u)) continue;
        float base = U[i].rel == 0 ? 1 : U[i].rel == 1 ? c->em : U[i].rel == 2 ? c->s->root_px : U[i].rel == 3 ? c->s->vw
                   : U[i].rel == 4 ? c->s->vh : fmin2(c->s->vw, c->s->vh);
        *px = f * U[i].k * base * (U[i].rel ? 1 : c->s->zoom);
        return 1;
    }
    return 0;
}

static Calc calc_sum(Ctx *c, const char **p, int depth);

static float calc_size(Ctx *c, const Calc *v) { return v->is_num ? v->num : v->px + v->pct * c->s->vw; }

static Calc calc_atom(Ctx *c, const char **pp, int depth)
{
    Calc r = {0};
    const char *p = *pp;
    while (is_ws(*p)) ++p;
    if (depth > 20) return r;
    if (*p == '(') {
        ++p;
        r = calc_sum(c, &p, depth + 1);
        while (is_ws(*p)) ++p;
        if (*p == ')') ++p; else r.ok = 0;
        *pp = p;
        return r;
    }
    static const char *const fn[] = { "calc(", "min(", "max(", "clamp(", "-webkit-calc(" };
    for (int f = 0; f < 5; ++f) {
        if (!istarts(p, fn[f])) continue;
        p += strlen(fn[f]);
        Calc v[3];
        int n = 0;
        do {
            Calc x = calc_sum(c, &p, depth + 1);
            if (!x.ok) return r;
            if (n < 3) v[n++] = x;
            else if (f == 1 ? calc_size(c, &x) < calc_size(c, &v[0]) : calc_size(c, &x) > calc_size(c, &v[0])) v[0] = x;
            while (is_ws(*p)) ++p;
        } while (*p == ',' && *++p);
        if (*p == ')') ++p;
        r = v[0];
        if (f == 1 || f == 2) {
            for (int i = 1; i < n; ++i)
                if (f == 1 ? calc_size(c, &v[i]) < calc_size(c, &r) : calc_size(c, &v[i]) > calc_size(c, &r)) r = v[i];
        } else if (f == 3 && n == 3) {
            r = v[1];
            if (calc_size(c, &r) > calc_size(c, &v[2])) r = v[2];
            if (calc_size(c, &r) < calc_size(c, &v[0])) r = v[0];
        }
        *pp = p;
        return r;
    }
    const char *q = p;
    double v = num_parse(&q);
    if (q == p) return r;
    const char *u = q;
    while (lc(*q) >= 'a' && lc(*q) <= 'z') ++q;
    if (*q == '%' && q == u) ++q;
    r.ok = 1;
    if (q == u) { r.is_num = 1; r.num = (float)v; }
    else r.ok = unit_len(c, v, u, (size_t)(q - u), &r.px, &r.pct);
    *pp = q;
    return r;
}

static Calc calc_mul(Ctx *c, const char **p, int depth)
{
    Calc r = calc_atom(c, p, depth);
    for (;;) {
        const char *q = *p;
        while (is_ws(*q)) ++q;
        if (!r.ok || (*q != '*' && *q != '/')) return r;
        char op = *q++;
        Calc b = calc_atom(c, &q, depth);
        *p = q;
        if (!b.ok) return b;
        if (op == '/') {
            if (!b.is_num || b.num == 0) { r.ok = 0; return r; }
            r.px /= b.num; r.pct /= b.num; r.num /= b.num;
        } else {
            if (!b.is_num) { Calc t = r; r = b; b = t; }
            if (!b.is_num) { r.ok = 0; return r; }
            r.px *= b.num; r.pct *= b.num; r.num *= b.num;
        }
    }
}

static Calc calc_sum(Ctx *c, const char **p, int depth)
{
    Calc r = calc_mul(c, p, depth);
    for (;;) {
        const char *q = *p;
        while (is_ws(*q)) ++q;
        if (!r.ok || (*q != '+' && *q != '-')) return r;
        float s = *q++ == '-' ? -1.0f : 1.0f;
        Calc b = calc_mul(c, &q, depth);
        *p = q;
        if (!b.ok) return b;
        if (b.is_num != r.is_num) { /* "0" next to a length */
            if (b.is_num && b.num == 0) continue;
            if (r.is_num && r.num == 0) r.is_num = 0; else { r.ok = 0; return r; }
        }
        r.px += s * b.px; r.pct += s * b.pct; r.num += s * b.num;
    }
}

static int parse_len(Ctx *c, const char *v, Len *out)
{
    if (ieq(v, "auto")) { *out = (Len){ 0, 0, L_AUTO }; return 1; }
    if (ieq(v, "none")) { *out = (Len){ 0, 0, L_NONE }; return 1; }
    if (ieq(v, "min-content")) { *out = (Len){ 0, 0, L_MIN }; return 1; }
    if (ieq(v, "max-content")) { *out = (Len){ 0, 0, L_MAX }; return 1; }
    if (istarts(v, "fit-content")) { *out = (Len){ 0, 0, L_FIT }; return 1; }
    const char *p = v;
    Calc r = calc_atom(c, &p, 0);
    while (is_ws(*p)) ++p;
    if (!r.ok || *p) return 0;
    if (r.is_num) { if (r.num != 0) return 0; r.px = 0; }
    *out = (Len){ r.px, r.pct, L_LEN };
    return 1;
}

static int parse_px(Ctx *c, const char *v, float *out)
{
    Len l;
    if (!parse_len(c, v, &l) || l.kind != L_LEN) return 0;
    *out = l.px;
    return 1;
}

static float parse_num(Ctx *c, const char *v, float def)
{
    const char *p = v;
    Calc r = calc_atom(c, &p, 0);
    if (!r.ok) return def;
    return r.is_num ? r.num : r.pct;
}

static float hue(float p, float q, float t)
{
    if (t < 0) t += 1;
    if (t > 1) t -= 1;
    if (t < 1.0f / 6) return p + (q - p) * 6 * t;
    if (t < 0.5f) return q;
    if (t < 2.0f / 3) return p + (q - p) * (2.0f / 3 - t) * 6;
    return p;
}

static uint32_t byte_of(double v) { return v <= 0 ? 0 : v >= 255 ? 255u : (uint32_t)(v + 0.5); }

static int parse_color(const char *v, uint32_t cur, uint32_t *out)
{
    while (is_ws(*v)) ++v;
    if (*v == '#') {
        uint32_t x = 0;
        int n = 0;
        for (++v; *v && !is_ws(*v); ++v, ++n) {
            int c = lc(*v), d = is_digit(c) ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
            if (d < 0 || n >= 8) return 0;
            x = (x << 4) | (uint32_t)d;
        }
        if (n == 3) *out = 0xFF000000u | ((x >> 8) & 15) * 0x110000u | ((x >> 4) & 15) * 0x1100u | (x & 15) * 0x11u;
        else if (n == 4) *out = (x & 15) * 0x11000000u | ((x >> 12) & 15) * 0x110000u | ((x >> 8) & 15) * 0x1100u | ((x >> 4) & 15) * 0x11u;
        else if (n == 6) *out = 0xFF000000u | x;
        else if (n == 8) *out = (x << 24) | (x >> 8);
        else return 0;
        return 1;
    }
    if (istarts(v, "rgb") || istarts(v, "hsl")) {
        int hsl = lc(v[0]) == 'h', n = 0;
        double c[4] = { 0, 0, 0, 1 };
        int pct[4] = {0};
        const char *p = strchr(v, '(');
        if (!p) return 0;
        for (++p; *p && *p != ')' && n < 4; ) {
            while (is_ws(*p) || *p == ',' || *p == '/') ++p;
            const char *q = p;
            c[n] = num_parse(&p);
            if (p == q) { if (istarts(p, "none")) { p += 4; ++n; continue; } return 0; }
            if (*p == '%') { pct[n] = 1; ++p; }
            else if (istarts(p, "turn")) { c[n] *= 360; }
            while (lc(*p) >= 'a' && lc(*p) <= 'z') ++p;
            ++n;
        }
        if (n < 3) return 0;
        double al = pct[3] ? c[3] / 100 : c[3];
        uint32_t r, g, b;
        if (hsl) {
            float h = (float)fmod(c[0], 360) / 360, s = (float)c[1] / 100, l = (float)c[2] / 100;
            if (h < 0) h += 1;
            float q = l < 0.5f ? l * (1 + s) : l + s - l * s, pp = 2 * l - q;
            r = byte_of(255 * hue(pp, q, h + 1.0f / 3));
            g = byte_of(255 * hue(pp, q, h));
            b = byte_of(255 * hue(pp, q, h - 1.0f / 3));
        } else {
            r = byte_of(pct[0] ? c[0] * 2.55 : c[0]);
            g = byte_of(pct[1] ? c[1] * 2.55 : c[1]);
            b = byte_of(pct[2] ? c[2] * 2.55 : c[2]);
        }
        *out = (byte_of(al * 255) << 24) | (r << 16) | (g << 8) | b;
        return 1;
    }
    if (ieq(v, "transparent")) { *out = 0; return 1; }
    if (ieq(v, "currentcolor")) { *out = cur; return 1; }
    static const struct { const char *n; uint32_t c; } sys[] = { { "canvas", 0xFFFFFFFF }, { "canvastext", 0xFF000000 }, { "linktext", 0xFF0645AD },
        { "buttonface", 0xFFEFEFEF }, { "buttontext", 0xFF000000 }, { "field", 0xFFFFFFFF }, { "fieldtext", 0xFF000000 }, { "graytext", 0xFF808080 } };
    for (size_t i = 0; i < sizeof(sys) / sizeof(sys[0]); ++i) if (ieq(v, sys[i].n)) { *out = sys[i].c; return 1; }
    int first = lc(*v);
    for (size_t i = 0; i < sizeof(COLORS) / sizeof(COLORS[0]); ++i)
        if (COLORS[i].name[0] == first && ieq(v, COLORS[i].name)) { *out = 0xFF000000u | COLORS[i].rgb; return 1; }
    return 0;
}

/* Next blank-separated token (functions stay whole; '/' and ',' are tokens of their own) */
static int token(const char **pp, char *out, size_t cap)
{
    const char *p = *pp;
    while (is_ws(*p)) ++p;
    if (!*p) { *pp = p; return 0; }
    const char *e = p + strlen(p), *q = (*p == '/' || *p == ',') ? p + 1 : scan_to(p, e, " \t\n\r\f,/");
    size_t n = (size_t)(q - p);
    if (n >= cap) n = cap - 1;
    memcpy(out, p, n);
    out[n] = '\0';
    *pp = q;
    return 1;
}

static const Var *var_find(const Style *st, uint32_t h)
{
    for (const Var *v = st->vars; v; v = v->next) if (v->h == h) return v;
    return 0;
}

/* Replaces var(); returns 0 if a variable is missing without fallback */
static int expand(const Style *st, const char *v, Buf *b, int depth)
{
    if (depth > 12 || b->len > 16384) return 0;
    while (*v) {
        const char *q = istr(v, "var(");
        if (!q) { buf_str(b, v); return 1; }
        buf_add(b, v, (size_t)(q - v));
        const char *e = v + strlen(v), *s = skip_ws(q + 4, e), *end = scan_to(s, e, ")"), *comma = scan_to(s, end, ",");
        const char *ne = comma;
        while (ne > s && is_ws(ne[-1])) --ne;
        const Var *x = var_find(st, hash_n(s, (size_t)(ne - s)));
        size_t mark = b->len;
        int ok = x && x->value && expand(st, x->value, b, depth + 1);
        if (!ok) {
            b->len = mark;
            if (b->p) b->p[mark] = '\0';
            if (comma == end) return 0;
            char *fb = (char *)xmalloc((size_t)(end - comma));
            memcpy(fb, comma + 1, (size_t)(end - comma - 1));
            fb[end - comma - 1] = '\0';
            ok = expand(st, fb, b, depth + 1);
            free(fb);
            if (!ok) return 0;
        }
        v = end < e ? end + 1 : e;
    }
    return 1;
}

static int pick(const char *v, const char *const *names, const uint8_t *vals)
{
    int first = lc(*v);
    for (int i = 0; names[i]; ++i) if (names[i][0] == first && ieq(v, names[i])) return vals[i];
    return -1;
}
#define PICK(dst, ...) do { static const char *const nm_[] = { __VA_ARGS__, 0 }; \
    int r_ = pick(v, nm_, vals_); if (r_ >= 0) (dst) = (uint8_t)r_; } while (0)

static void sides(Ctx *c, const char *v, Len *o, int allow_auto)
{
    char t[4][160];
    int n = 0;
    Len l[4];
    while (n < 4 && token(&v, t[n], sizeof(t[0]))) { if (!parse_len(c, t[n], &l[n]) || (l[n].kind != L_LEN && !allow_auto)) return; ++n; }
    if (!n) return;
    o[0] = l[0];
    o[1] = n > 1 ? l[1] : l[0];
    o[2] = n > 2 ? l[2] : l[0];
    o[3] = n > 3 ? l[3] : o[1];
}

static int border_style(const char *v)
{
    static const char *const nm[] = { "none", "hidden", "solid", "dashed", "dotted", "double", "groove", "ridge", "inset", "outset", 0 };
    static const uint8_t vals[] = { 0, 0, 1, 2, 3, 1, 1, 1, 1, 1 };
    return pick(v, nm, vals);
}
static int border_width(Ctx *c, const char *v, float *w)
{
    if (ieq(v, "thin")) { *w = c->s->zoom; return 1; }
    if (ieq(v, "medium")) { *w = 3 * c->s->zoom; return 1; }
    if (ieq(v, "thick")) { *w = 5 * c->s->zoom; return 1; }
    return parse_px(c, v, w);
}

static void border(Ctx *c, const char *v, int mask)
{
    char t[160];
    float w = 3, x;
    uint32_t col = c->st->color, cc;
    int s = 0, k;
    while (token(&v, t, sizeof(t))) {
        if ((k = border_style(t)) >= 0) s = k;
        else if (border_width(c, t, &x)) w = x;
        else if (parse_color(t, c->st->color, &cc)) col = cc;
    }
    for (int i = 0; i < 4; ++i) if (mask & (1 << i)) { c->st->bw[i] = w; c->st->bs[i] = (uint8_t)s; c->st->bc[i] = col; }
}

static void font_family(const Sheet *s, Style *st, const char *v)
{
    char t[96];
    st->face = 0;
    while (*v) {
        const char *e = scan_to(v, v + strlen(v), ",");
        while (v < e && (is_ws(*v) || *v == '"' || *v == '\'')) ++v;
        size_t n = 0;
        while (v < e && *v != '"' && *v != '\'' && n + 1 < sizeof(t)) t[n++] = *v++;
        t[n] = '\0';
        v = *e ? e + 1 : e;
        if (istarts(t, "material icons") || istarts(t, "material symbols")) { st->hidden = 1; return; } /* icon names need ligatures */
        if (!st->face) {
            while (n && is_ws(t[n - 1])) t[--n] = '\0';
            uint32_t h = hash_lc(t, n);
            for (const FontFace *f = s->faces; f && !st->face; f = f->next) if (f->name_h == h) st->face = (uint16_t)f->id;
        }
        if (istr(t, "mono") || istr(t, "courier") || istr(t, "consolas") || istr(t, "menlo")) { st->family = 2; return; }
        if (istr(t, "sans") || istr(t, "arial") || istr(t, "helvetica") || istr(t, "system") || istr(t, "verdana") || istr(t, "roboto") ||
            istr(t, "segoe") || istr(t, "tahoma") || istr(t, "inter")) { st->family = 0; return; }
        if (istr(t, "serif") || istr(t, "georgia") || istr(t, "times") || istr(t, "garamond") || istr(t, "cambria") || istr(t, "libertine") ||
            istr(t, "palatino")) { st->family = 1; return; }
    }
}

static int font_size(Ctx *c, const char *v, float *out)
{
    static const struct { const char *n; float px; } K[] = { { "xx-small", 9 }, { "x-small", 10 }, { "small", 13 }, { "medium", 16 },
        { "large", 18 }, { "x-large", 24 }, { "xx-large", 32 }, { "xxx-large", 48 } };
    float base = c->parent ? c->parent->font_px : 16 * c->s->zoom;
    for (int i = 0; i < 8; ++i) if (ieq(v, K[i].n)) { *out = K[i].px * c->s->zoom; return 1; }
    if (ieq(v, "smaller")) { *out = base / 1.2f; return 1; }
    if (ieq(v, "larger"))  { *out = base * 1.2f; return 1; }
    Len l;
    float em = c->em;
    c->em = base;
    int ok = parse_len(c, v, &l) && l.kind == L_LEN;
    c->em = em;
    if (!ok) return 0;
    *out = l.px + l.pct * base;
    return *out >= 0;
}

static void font_weight(Style *st, const char *v)
{
    if (ieq(v, "bold") || ieq(v, "bolder")) st->weight = 700;
    else if (ieq(v, "normal") || ieq(v, "lighter")) st->weight = 400;
    else if (is_digit(*v)) st->weight = (uint16_t)atoi(v);
    st->bold = st->weight >= 600;
}

static void line_height(Ctx *c, const char *v)
{
    if (ieq(v, "normal")) { c->st->line_h = -1.2f; return; }
    const char *p = v;
    Calc r = calc_atom(c, &p, 0);
    if (!r.ok) return;
    if (r.is_num) c->st->line_h = r.num > 0 ? -r.num : 0;
    else c->st->line_h = r.px + r.pct * c->st->font_px;
}

/* font: [style weight] size[/line-height] family */
static void font_short(Ctx *c, const char *v, int size_only)
{
    char t[160];
    int have = 0;
    float px;
    if (!size_only) { font_weight(c->st, "normal"); c->st->italic = 0; c->st->line_h = -1.2f; }
    while (!have && token(&v, t, sizeof(t))) {
        if (ieq(t, "italic") || ieq(t, "oblique")) { if (!size_only) c->st->italic = 1; }
        else if (ieq(t, "bold") || ieq(t, "bolder") || (is_digit(t[0]) && strlen(t) == 3 && t[1] == '0')) { if (!size_only) font_weight(c->st, t); }
        else if (font_size(c, t, &px)) { have = 1; if (size_only) c->st->font_px = px; }
    }
    if (size_only || !have) return;
    while (is_ws(*v)) ++v;
    if (*v == '/') { ++v; if (token(&v, t, sizeof(t))) line_height(c, t); }
    font_family(c->s, c->st, v);
}

static const Shadow *shadows(Ctx *c, const char *v)
{
    Shadow *head = 0, **tail = &head;
    const char *e = v + strlen(v);
    for (int n = 0; v < e && n < 6; ++n) {
        const char *q = scan_to(v, e, ","), *p;
        char *one = trimmed(c->s->sa, v, q), t[160];
        float x[4] = {0}, f;
        uint32_t col = c->st->color, cc;
        int k = 0, inset = 0;
        p = one;
        while (token(&p, t, sizeof(t))) {
            if (ieq(t, "inset")) inset = 1;
            else if (k < 4 && parse_px(c, t, &f)) x[k++] = f;
            else if (parse_color(t, c->st->color, &cc)) col = cc;
        }
        v = q < e ? q + 1 : e;
        if (k < 2 || !(col >> 24)) continue;
        Shadow *s = (Shadow *)ar_alloc(c->s->sa, sizeof(Shadow));
        *s = (Shadow){ 0, x[0], x[1], fmin2(fmax2(x[2], 0), 200), x[3], col, (uint8_t)inset };
        *tail = s;
        tail = &s->next;
    }
    return head;
}

static float parse_angle(const char *v, int *ok)
{
    const char *p = v;
    double d = num_parse(&p);
    *ok = p != v && (istarts(p, "deg") || istarts(p, "turn") || istarts(p, "rad") || istarts(p, "grad") || (d == 0 && !*p));
    if (istarts(p, "turn")) d *= 360;
    else if (istarts(p, "rad")) return (float)d;
    else if (istarts(p, "grad")) d *= 0.9;
    return (float)(d * 3.14159265358979 / 180);
}

static int bg_pos(Ctx *c, const char *t, Len *o);

static Grad *gradient(Ctx *c, const char *t)
{
    const char *open = strchr(t, '('), *p = open + 1, *e = t + strlen(t);
    if (e > p && e[-1] == ')') --e;
    int old = istarts(t, "-webkit-") || istarts(t, "-moz-") || istarts(t, "-o-"), first = 1;
    if (istarts(t, "-webkit-gradient")) return 0;
    Grad *g = (Grad *)ar_alloc(c->s->sa, sizeof(Grad));
    g->kind = istr(t, "radial-") && istr(t, "radial-") < open ? 1 : istr(t, "conic-") && istr(t, "conic-") < open ? 2 : 0;
    g->repeat = istr(t, "repeating-") && istr(t, "repeating-") < open;
    g->angle = g->kind ? 0 : 3.14159265f;
    g->cx = g->cy = (Len){ 0, 0.5f, L_LEN };
    while (p < e) {
        const char *q = scan_to(p, e, ",");
        char *one = trimmed(c->s->sa, p, q), x[160];
        const char *w = one;
        uint32_t col;
        int stop = 0, ok;
        p = q < e ? q + 1 : e;
        float pos[2] = {0}, pct[2] = {0};
        int np = 0;
        while (token(&w, x, sizeof(x))) {
            Len l;
            if (!stop && parse_color(x, c->st->color, &col)) { stop = 1; continue; }
            if (first && !stop) break;
            if (g->kind == 2) { float a = parse_angle(x, &ok); if (ok) { if (np < 2) pct[np++] = a / 6.2831853f; continue; } }
            if (np < 2 && parse_len(c, x, &l) && l.kind == L_LEN) { pos[np] = l.px; pct[np++] = l.pct; }
        }
        if (stop) {
            for (int i = 0; i < (np ? np : 1); ++i)
                if (g->n < 12) g->st[g->n++] = (Stop){ col, pos[i], pct[i], (uint8_t)(np > 0) };
        } else if (first) {
            float a = parse_angle(one, &ok);
            if (g->kind == 0 && ok) g->angle = old ? 1.5707963f - a : a;
            else if (g->kind == 0) {
                int m = (istr(one, "top") ? 1 : 0) | (istr(one, "right") ? 2 : 0) | (istr(one, "bottom") ? 4 : 0) | (istr(one, "left") ? 8 : 0);
                if (old) m = ((m & 3) << 2) | (m >> 2);
                g->corner = (uint8_t)m;
            } else {
                int at = 0, k = 0, nr = 0;
                w = one;
                while (token(&w, x, sizeof(x))) {
                    Len l;
                    if (ieq(x, "at")) { at = 1; continue; }
                    if (ieq(x, "from")) { if (token(&w, x, sizeof(x))) g->angle = parse_angle(x, &ok); continue; }
                    if (at && bg_pos(c, x, &l)) {
                        if (k == 0 && !ieq(x, "top") && !ieq(x, "bottom")) g->cx = l; else g->cy = l;
                        ++k;
                        continue;
                    }
                    if (ieq(x, "circle")) g->circle = 1;
                    else if (ieq(x, "closest-side")) g->extent = 1;
                    else if (ieq(x, "farthest-side")) g->extent = 2;
                    else if (parse_len(c, x, &l) && l.kind == L_LEN) { if (nr++) g->ry = l; else { g->rx = g->ry = l; g->circle = 1; } g->extent = 3; }
                }
                if (nr > 1) g->circle = 0;
            }
        }
        first = 0;
    }
    return g->n ? g : 0;
}

static void bg_image(Ctx *c, const char *t)
{
    if (istarts(t, "url(")) {
        const char *p = t + 4, *e = t + strlen(t);
        while (is_ws(*p) || *p == '"' || *p == '\'') ++p;
        while (e > p && (e[-1] == ')' || e[-1] == '"' || e[-1] == '\'' || is_ws(e[-1]))) --e;
        c->st->bg_url = ar_strn(c->s->sa, p, (size_t)(e - p));
    } else if (istr(t, "gradient(")) {
        Grad *g = gradient(c, t);
        const Grad **at = &c->st->grads;
        int n = 0;
        if (!g) return;
        while (*at && n < 8) { at = (const Grad **)(uintptr_t)&(*at)->next; ++n; }
        g->over = !c->st->bg_url;
        if (n < 8) *at = g;
    } else if (ieq(t, "none")) {
        c->st->bg_url = 0;
        c->st->grads = 0;
    }
}

static int bg_pos(Ctx *c, const char *t, Len *o)
{
    if (ieq(t, "left") || ieq(t, "top")) { *o = (Len){ 0, 0, L_LEN }; return 1; }
    if (ieq(t, "center")) { *o = (Len){ 0, 0.5f, L_LEN }; return 1; }
    if (ieq(t, "right") || ieq(t, "bottom")) { *o = (Len){ 0, 1, L_LEN }; return 1; }
    return parse_len(c, t, o) && o->kind == L_LEN;
}

static void bg_position(Ctx *c, const char *v)
{
    char t[160];
    Len l;
    int n = 0;
    while (token(&v, t, sizeof(t)) && *t != ',') {
        if (!bg_pos(c, t, &l)) continue;
        int vert = ieq(t, "top") || ieq(t, "bottom") || (n && !ieq(t, "left") && !ieq(t, "right"));
        if (vert) c->st->bg_y = l; else c->st->bg_x = l;
        if (!n && !vert) c->st->bg_y = (Len){ 0, 0.5f, L_LEN };
        ++n;
    }
}

static int bg_repeat(const char *t)
{
    static const char *const nm[] = { "repeat", "repeat-x", "repeat-y", "no-repeat", "space", "round", 0 };
    static const uint8_t vals[] = { 3, 1, 2, 0, 3, 3 };
    return pick(t, nm, vals);
}

/* One token of a size; n = tokens before it. Returns 0 if it is something else */
static int bg_size(Ctx *c, const char *t, int n)
{
    Len l;
    if (ieq(t, "cover") || ieq(t, "contain")) { c->st->bg_size = ieq(t, "cover") ? 1 : 2; return 1; }
    if (n > 1 || !parse_len(c, t, &l) || (l.kind != L_LEN && l.kind != L_AUTO)) return 0;
    if (!n) { c->st->bg_size = 3; c->st->bg_w = l; c->st->bg_h = (Len){ 0, 0, L_AUTO }; }
    else c->st->bg_h = l;
    if (c->st->bg_w.kind == L_AUTO && c->st->bg_h.kind == L_AUTO) c->st->bg_size = 0;
    return 1;
}

/* mask and background share position, size and repeat: only one of them has a picture in practice */
static void mask(Ctx *c, const char *v)
{
    static char t[8192];
    int slash = 0, pos = 0, sized = 0, r;
    Len l;
    c->st->mask_url = 0;
    if (strlen(v) > 30000) return;
    while (token(&v, t, sizeof(t)) && *t != ',') {
        if (*t == '/') slash = 1;
        else if (istarts(t, "url(")) {
            if (strlen(t) == sizeof(t) - 1) continue;
            const char *keep = c->st->bg_url;
            bg_image(c, t);
            c->st->mask_url = c->st->bg_url;
            c->st->bg_url = keep;
        } else if (slash) { if (bg_size(c, t, sized)) ++sized; }
        else if ((r = bg_repeat(t)) >= 0) c->st->bg_repeat = (uint8_t)r;
        else if (bg_pos(c, t, &l)) { if (pos++) c->st->bg_y = l; else { c->st->bg_x = l; c->st->bg_y = (Len){ 0, 0.5f, L_LEN }; } }
    }
}

/* Only the translation matters for layout; a scale of 0 hides the element */
static void transform(Ctx *c, const char *v)
{
    Style *st = c->st;
    st->tx = st->ty = (Len){ 0, 0, L_LEN };
    const char *e = v + strlen(v);
    while (*v) {
        while (is_ws(*v)) ++v;
        const char *o = scan_to(v, e, "("), *q;
        if (!*v) break;
        const char *name = v;
        while (*o && *o != '(') ++o;
        if (!*o) break;
        q = scan_to(o + 1, e, ")");
        char *args = trimmed(c->s->sa, o + 1, q), *y = strchr(args, ',');
        Len a = { 0, 0, L_LEN }, b = { 0, 0, L_LEN };
        if (y && !istr(args, "(")) *y++ = '\0'; else y = 0;
        for (size_t n = strlen(args); n && is_ws(args[n - 1]); ) args[--n] = '\0';
        if (y) { char *z = strchr(y, ','); if (z) *z = '\0'; while (is_ws(*y)) ++y; for (size_t n = strlen(y); n && is_ws(y[n - 1]); ) y[--n] = '\0'; }
        if (istarts(name, "translate")) {
            (void)parse_len(c, args, &a);
            if (y) (void)parse_len(c, y, &b);
            if (lc(name[9]) == 'y') { b = a; a = (Len){ 0, 0, L_LEN }; }
            if (lc(name[9]) != 'z') { st->tx.px += a.px; st->tx.pct += a.pct; st->ty.px += b.px; st->ty.pct += b.pct; }
        } else if (istarts(name, "scale")) {
            const char *p = args;
            if (num_parse(&p) == 0 && p != args) st->opacity = 0;
        }
        v = *q ? q + 1 : q;
    }
}

static SvgStyle *svg_style(Ctx *c)
{
    Style *st = c->st;
    if (!st->svg || (c->parent && st->svg == c->parent->svg)) {
        SvgStyle *n = (SvgStyle *)ar_alloc(c->s->sa, sizeof(SvgStyle));
        if (st->svg) *n = *st->svg;
        else {
            n->fill = (Paint){ PAINT_COLOR, 0xFF000000u, 0 };
            n->stop = n->fill;
            n->stroke_w = n->fill_op = n->stroke_op = n->stop_op = 1;
            n->miter = 4;
        }
        n->clip = 0;
        n->stop_op = 1;
        st->svg = n;
    }
    return (SvgStyle *)(uintptr_t)st->svg;
}

static const char *url_id(Ctx *c, const char *v)
{
    const char *h = strchr(v, '#'), *e;
    if (!istarts(v, "url(") || !h) return 0;
    for (e = ++h; *e && *e != ')' && *e != '"' && *e != '\''; ++e) {}
    return ar_strn(c->s->sa, h, (size_t)(e - h));
}

static void paint_value(Ctx *c, const char *v, Paint *o)
{
    uint32_t col;
    if (istarts(v, "url(")) {
        const char *id = url_id(c, v), *f = strchr(v, ')');
        if (f && parse_color(f + 1, c->st->color, &col)) o->color = col; else o->color = 0;
        o->kind = PAINT_URL;
        o->id = id ? id : "";
    }
    else if (ieq(v, "none")) o->kind = PAINT_NONE;
    else if (ieq(v, "currentcolor") || ieq(v, "context-fill")) o->kind = PAINT_CURRENT;
    else if (parse_color(v, c->st->color, &col)) { o->kind = PAINT_COLOR; o->color = col; }
}

static void svg_prop(Ctx *c, int prop, const char *v)
{
    SvgStyle *s = svg_style(c);
    Len l;
    const char *p = v;
    double x;
    switch (prop) {
        case P_fill: paint_value(c, v, &s->fill); break;
        case P_stroke: paint_value(c, v, &s->stroke); break;
        case P_stop_color: paint_value(c, v, &s->stop); break;
        case P_fill_opacity: s->fill_op = fmin2(fmax2(parse_num(c, v, 1), 0), 1); break;
        case P_stroke_opacity: s->stroke_op = fmin2(fmax2(parse_num(c, v, 1), 0), 1); break;
        case P_stop_opacity: s->stop_op = fmin2(fmax2(parse_num(c, v, 1), 0), 1); break;
        case P_stroke_width:
            x = num_parse(&p);
            if (p != v && !*p) { s->stroke_w = (float)x; s->stroke_w_pct = 0; }
            else if (parse_len(c, v, &l) && l.kind == L_LEN) { s->stroke_w = l.px / c->s->zoom; s->stroke_w_pct = l.pct; }
            break;
        case P_fill_rule: s->evenodd = ieq(v, "evenodd"); break;
        case P_clip_rule: s->clip_evenodd = ieq(v, "evenodd"); break;
        case P_stroke_linecap: s->cap = ieq(v, "round") ? 1 : ieq(v, "square") ? 2 : 0; break;
        case P_stroke_linejoin: s->join = ieq(v, "round") ? 1 : ieq(v, "bevel") ? 2 : 0; break;
        case P_stroke_miterlimit: x = num_parse(&p); if (p != v) s->miter = (float)x; break;
        case P_stroke_dashoffset: x = num_parse(&p); if (p != v) s->dash_off = (float)x; break;
        case P_stroke_dasharray: {
            float sum = 0;
            s->n_dash = 0;
            while (*p && s->n_dash < 8) {
                while (is_ws(*p) || *p == ',') ++p;
                const char *q = p;
                x = num_parse(&p);
                if (p == q || x < 0) break;
                sum += s->dash[s->n_dash++] = (float)x;
                while (lc(*p) >= 'a' && lc(*p) <= 'z') ++p;
            }
            if (sum <= 0) s->n_dash = 0;
            break;
        }
        case P_text_anchor: s->anchor = ieq(v, "middle") ? 1 : ieq(v, "end") ? 2 : 0; break;
        default: break;
    }
}

static void background(Ctx *c, const char *v)
{
    static char t[8192];
    int r, slash = 0, pos = 0, sized = 0;
    uint32_t col;
    Len l;
    c->st->bg = 0;
    c->st->bg_url = 0;
    c->st->grads = 0;
    c->st->bg_repeat = 3;
    c->st->bg_x = c->st->bg_y = (Len){ 0, 0, L_LEN };
    c->st->bg_size = 0;
    if (strlen(v) > 30000) return;
    while (token(&v, t, sizeof(t))) {
        if (*t == '/') { slash = 1; continue; }
        if (*t == ',') { slash = pos = sized = 0; continue; }
        if (slash && bg_size(c, t, sized)) { ++sized; continue; }
        if (istarts(t, "url(") || istr(t, "gradient(")) {
            if (strlen(t) == sizeof(t) - 1) continue; /* oversized data URL */
            if (!istarts(t, "url(") || !c->st->bg_url) bg_image(c, t);
        } else if ((r = bg_repeat(t)) >= 0) c->st->bg_repeat = (uint8_t)r;
        else if (parse_color(t, c->st->color, &col)) c->st->bg = col;
        else if (!slash && bg_pos(c, t, &l)) {
            if (pos++) c->st->bg_y = l; else { c->st->bg_x = l; c->st->bg_y = (Len){ 0, 0.5f, L_LEN }; }
        }
    }
}

static int alignment(const char *v)
{
    static const char *const nm[] = { "auto", "normal", "start", "end", "flex-start", "flex-end", "left", "right", "center", "stretch", "baseline",
        "first baseline", "space-between", "space-around", "space-evenly", "self-start", "self-end", 0 };
    static const uint8_t vals[] = { AL_AUTO, AL_AUTO, AL_START, AL_END, AL_START, AL_END, AL_START, AL_END, AL_CENTER, AL_STRETCH, AL_START, AL_START,
        AL_BETWEEN, AL_AROUND, AL_EVENLY, AL_START, AL_END };
    int r = pick(v, nm, vals);
    return r < 0 ? AL_AUTO : r;
}

static void place2(const char *v, uint8_t *a, uint8_t *b)
{
    char t[64];
    if (!token(&v, t, sizeof(t))) return;
    *a = *b = (uint8_t)alignment(t);
    if (token(&v, t, sizeof(t))) *b = (uint8_t)alignment(t);
}

static void track(Ctx *c, Tracks *o, const char *t, int depth)
{
    if (*t == '[' || depth > 2) return;
    const char *e = t + strlen(t);
    if (istarts(t, "repeat(")) {
        const char *p = t + 7, *comma = scan_to(p, e, ",");
        int cnt = is_digit(*skip_ws(p, e)) ? atoi(skip_ws(p, e)) : -1;
        if (comma == e) return;
        char inner[256], x[160];
        snprintf(inner, sizeof(inner), "%s", comma + 1);
        size_t n = strlen(inner);
        if (n && inner[n - 1] == ')') inner[n - 1] = '\0';
        if (cnt < 0) { /* auto-fill / auto-fit */
            const char *q = inner;
            Tracks one = {0};
            if (token(&q, x, sizeof(x))) track(c, &one, x, depth + 1);
            if (one.n && o->n < GRID_TRACKS) { o->repeat_min = fmax2(one.t[0].kind == 0 ? one.t[0].v : one.t[0].min_px, 1); o->t[o->n++] = one.t[0]; }
            return;
        }
        for (int i = 0; i < cnt && o->n < GRID_TRACKS; ++i) {
            const char *q = inner;
            while (token(&q, x, sizeof(x))) track(c, o, x, depth + 1);
        }
        return;
    }
    if (o->n >= GRID_TRACKS) return;
    Track k = { 2, 0, 0, 0 };
    Len l;
    if (istarts(t, "minmax(")) {
        char a[96], b[96];
        const char *comma = scan_to(t + 7, e, ",");
        if (comma == e) return;
        size_t n = (size_t)(comma - (t + 7));
        snprintf(a, sizeof(a), "%s", t + 7);
        if (n < sizeof(a)) a[n] = '\0';
        snprintf(b, sizeof(b), "%s", skip_ws(comma + 1, e));
        n = strlen(b);
        if (n && b[n - 1] == ')') b[n - 1] = '\0';
        track(c, o, b, depth + 1);
        if (o->n && parse_len(c, a, &l) && l.kind == L_LEN) o->t[o->n - 1].min_px = l.px;
        return;
    }
    const char *p = t;
    double fr = num_parse(&p);
    if (p != t && ieq(p, "fr")) { k.kind = 1; k.v = (float)fr; k.min_px = -1; }
    else if (parse_len(c, t, &l) && l.kind == L_LEN) { k.kind = 0; k.v = l.px; k.pct = l.pct; }
    o->t[o->n++] = k;
}

static const Tracks *tracks(Ctx *c, const char *v)
{
    char t[300];
    if (ieq(v, "none") || ieq(v, "auto")) return 0;
    Tracks *o = (Tracks *)ar_alloc(c->s->sa, sizeof(Tracks));
    while (token(&v, t, sizeof(t))) if (*t != ',' && *t != '/') track(c, o, t, 0);
    return o->n ? o : 0;
}

static const Areas *areas(Ctx *c, const char *v)
{
    Areas *o = (Areas *)ar_alloc(c->s->sa, sizeof(Areas));
    while (*v && o->rows < 12) {
        while (*v && *v != '"' && *v != '\'') ++v;
        if (!*v) break;
        char q = *v++;
        int n = 0;
        while (*v && *v != q) {
            while (is_ws(*v)) ++v;
            const char *s = v;
            while (*v && *v != q && !is_ws(*v)) ++v;
            if (v > s && n < GRID_TRACKS) o->cell[o->rows][n++] = (*s == '.') ? 0 : hash_n(s, (size_t)(v - s));
        }
        if (*v) ++v;
        if (n > o->cols) o->cols = (uint8_t)n;
        o->rows++;
    }
    return o->rows ? o : 0;
}

static void grid_line(const char *v, int16_t *line, uint8_t *span, uint32_t *area)
{
    while (is_ws(*v)) ++v;
    if (istarts(v, "span")) { int n = atoi(v + 4); *span = (uint8_t)(n < 1 ? 1 : n > 50 ? 50 : n); }
    else if (is_digit(*v) || *v == '-') { if (is_digit(v[*v == '-'])) *line = (int16_t)atoi(v); }
    else if (*v && !ieq(v, "auto") && area) *area = hash_n(v, strlen(v));
}

static void grid_pair(const char *v, int16_t *a, int16_t *b, uint8_t *span)
{
    char t[64];
    snprintf(t, sizeof(t), "%s", v);
    char *s = strchr(t, '/');
    *a = *b = 0;
    *span = 1;
    if (s) *s = '\0';
    for (size_t n = strlen(t); n && is_ws(t[n - 1]); ) t[--n] = '\0';
    grid_line(t, a, span, 0);
    if (s) grid_line(s + 1, b, span, 0);
}

static const char *content_str(Ctx *c, const Node *n, const char *v)
{
    if (ieq(v, "none") || ieq(v, "normal")) return 0;
    Buf b = {0};
    const char *e = v + strlen(v);
    while (*v) {
        while (is_ws(*v)) ++v;
        if (*v == '/') break;
        if (*v == '"' || *v == '\'') {
            const char *end = skip_str(v, e), *p = v + 1;
            while (p < end - 1) {
                if (*p != '\\') { buf_ch(&b, *p++); continue; }
                ++p;
                uint32_t x = 0;
                int h = 0;
                while (h < 6 && (is_digit(*p) || (lc(*p) >= 'a' && lc(*p) <= 'f'))) {
                    x = x * 16 + (uint32_t)(is_digit(*p) ? *p - '0' : lc(*p) - 'a' + 10);
                    ++p; ++h;
                }
                if (h) { if (is_ws(*p)) ++p; buf_utf8(&b, x); }
                else if (p < end - 1) buf_ch(&b, *p++);
            }
            v = end;
        } else if (istarts(v, "attr(")) {
            char t[64];
            v += 5;
            while (is_ws(*v)) ++v;
            size_t k = ident(&v, e, t, sizeof(t));
            const char *x = k ? attr(n, t) : 0;
            if (x) buf_str(&b, x);
            while (*v && *v != ')') ++v;
            if (*v) ++v;
        } else if (istarts(v, "open-quote"))  { buf_str(&b, "\xE2\x80\x9C"); v += 10; }
        else if (istarts(v, "close-quote")) { buf_str(&b, "\xE2\x80\x9D"); v += 11; }
        else { const char *q = scan_to(v, e, " "); v = q > v ? q : v + 1; }
    }
    const char *r = ar_strn(c->s->sa, b.p ? b.p : "", b.len);
    buf_free(&b);
    return r;
}

static void apply(Ctx *c, const Node *node, int prop, const char *v)
{
    Style *st = c->st;
    const Style *pa = c->parent;
    Len l;
    float f;
    uint32_t col;
    char t[160];

    if (ieq(v, "inherit") || ieq(v, "unset") || ieq(v, "initial") || ieq(v, "revert") || ieq(v, "revert-layer")) {
        int inh = lc(v[2]) == 'h', set = !(lc(v[0]) == 'r');
        static const Style zero;
        const Style *src = inh && pa ? pa : 0;
        if (!set) return;
        int unset = lc(v[0]) == 'u';
        switch (prop) {
            case P_color: st->color = (src || unset) && pa ? pa->color : 0xFF000000u; break;
            case P_font_weight: st->bold = (src || unset) && pa ? pa->bold : 0; st->weight = (src || unset) && pa ? pa->weight : 400; break;
            case P_font_style: st->italic = (src || unset) && pa ? pa->italic : 0; break;
            case P_font_family: st->family = (src || unset) && pa ? pa->family : 0; st->face = (src || unset) && pa ? pa->face : 0; break;
            case P_line_height: st->line_h = (src || unset) && pa ? pa->line_h : -1.2f; break;
            case P_text_align: st->align = (src || unset) && pa ? pa->align : 0; break;
            case P_visibility: st->hidden = (src || unset) && pa ? pa->hidden : 0; break;
            case P_white_space: st->ws = (src || unset) && pa ? pa->ws : 0; break;
            case P_background: case P_background_color: st->bg = src ? src->bg : 0; if (prop == P_background) { st->bg_url = src ? src->bg_url : 0; st->grads = src ? src->grads : 0; } break;
            case P_background_image: st->bg_url = src ? src->bg_url : 0; st->grads = src ? src->grads : 0; break;
            case P_box_shadow: st->shadow = 0; break;
            case P_text_shadow: st->text_shadow = (src || unset) && pa ? pa->text_shadow : 0; break;
            case P_transform: st->tx = st->ty = (Len){ 0, 0, L_LEN }; break;
            case P_fill: if (pa && pa->svg) svg_style(c)->fill = pa->svg->fill; break;
            case P_opacity: st->opacity = 1; break;
            case P_z_index: st->has_z = 0; st->z = 0; break;
            case P_top: case P_right: case P_bottom: case P_left: st->inset[prop == P_top ? 0 : prop == P_right ? 1 : prop == P_bottom ? 2 : 3] = (Len){ 0, 0, L_AUTO }; break;
            case P_border_radius: st->radius = 0; break;
            case P_display: st->display = src ? src->display : D_INLINE; break;
            case P_position: st->position = src ? src->position : 0; break;
            case P_float: st->flt = 0; break;
            case P_text_decoration: st->deco = 0; break;
            case P_width: st->w = src ? src->w : zero.w; break;
            case P_height: st->h = src ? src->h : zero.h; break;
            case P_max_width: st->max_w = src ? src->max_w : (Len){ 0, 0, L_NONE }; break;
            case P_max_height: st->max_h = src ? src->max_h : (Len){ 0, 0, L_NONE }; break;
            case P_min_width: st->min_w = src ? src->min_w : zero.min_w; break;
            case P_min_height: st->min_h = src ? src->min_h : zero.min_h; break;
            case P_margin: for (int i = 0; i < 4; ++i) st->m[i] = src ? src->m[i] : (Len){ 0, 0, L_LEN }; break;
            case P_padding: for (int i = 0; i < 4; ++i) st->p[i] = src ? src->p[i] : (Len){ 0, 0, L_LEN }; break;
            case P_border: for (int i = 0; i < 4; ++i) { st->bs[i] = src ? src->bs[i] : 0; st->bw[i] = src ? src->bw[i] : 0; st->bc[i] = src ? src->bc[i] : 0; } break;
            case P_box_sizing: st->border_box = src ? src->border_box : 0; break;
            case P_overflow: st->overflow = 0; break;
            case P_all: { const Var *vars = st->vars; uint8_t d = st->display; *st = *css_anon(c->s->sa, pa ? pa : st, d); st->vars = vars; break; }
            default: break;
        }
        return;
    }

    switch (prop) {
    case P_color: if (parse_color(v, pa ? pa->color : 0xFF000000u, &col)) st->color = col; break;
    case P_font_size: case P_font: break; /* first pass; the rest of font: below */
    case P_font_family: font_family(c->s, st, v); break;
    case P_font_weight: font_weight(st, v); break;
    case P_font_style: st->italic = ieq(v, "italic") || istarts(v, "oblique"); break;
    case P_line_height: line_height(c, v); break;
    case P_letter_spacing: if (ieq(v, "normal")) st->letter = 0; else if (parse_px(c, v, &f)) st->letter = f; break;
    case P_text_indent: if (parse_len(c, v, &l) && l.kind == L_LEN) st->indent = l.px; break;
    case P_text_align: {
        static const uint8_t vals_[] = { TA_LEFT, TA_LEFT, TA_RIGHT, TA_RIGHT, TA_CENTER, TA_CENTER, TA_JUSTIFY };
        PICK(st->align, "left", "start", "right", "end", "center", "-webkit-center", "justify");
        break;
    }
    case P_text_transform: {
        static const uint8_t vals_[] = { TR_NONE, TR_UPPER, TR_LOWER, TR_CAPITAL };
        PICK(st->transform, "none", "uppercase", "lowercase", "capitalize");
        break;
    }
    case P_text_decoration: case P_text_decoration_line:
        st->deco = (uint8_t)((istr(v, "underline") ? DECO_UNDER : 0) | (istr(v, "line-through") ? DECO_THROUGH : 0) | (istr(v, "overline") ? DECO_OVER : 0));
        break;
    case P_white_space: {
        static const uint8_t vals_[] = { WS_NORMAL, WS_NOWRAP, WS_PRE, WS_PRE_WRAP, WS_PRE_LINE, WS_PRE_WRAP };
        PICK(st->ws, "normal", "nowrap", "pre", "pre-wrap", "pre-line", "break-spaces");
        break;
    }
    case P_word_break: if (ieq(v, "break-all") || ieq(v, "break-word")) st->wrap_any = 1; else st->wrap_any = 0; break;
    case P_overflow_wrap: case P_word_wrap: st->wrap_any = !ieq(v, "normal"); break;
    case P_visibility: st->hidden = ieq(v, "hidden") || ieq(v, "collapse"); break;
    case P_list_style: case P_list_style_type: {
        static const char *const nm[] = { "none", "disc", "circle", "square", "decimal", "lower-alpha", "lower-latin", "upper-alpha", "upper-latin", "lower-roman", "upper-roman", 0 };
        static const uint8_t vals[] = { LS_NONE, LS_DISC, LS_CIRCLE, LS_SQUARE, LS_DECIMAL, LS_LALPHA, LS_LALPHA, LS_UALPHA, LS_UALPHA, LS_LROMAN, LS_UROMAN };
        while (token(&v, t, sizeof(t))) { int r = pick(t, nm, vals); if (r >= 0) st->list_style = (uint8_t)r; }
        break;
    }
    case P_border_collapse: st->collapse = ieq(v, "collapse"); break;
    case P_border_spacing:
        if (token(&v, t, sizeof(t)) && parse_px(c, t, &f)) st->spacing_x = st->spacing_y = f;
        if (token(&v, t, sizeof(t)) && parse_px(c, t, &f)) st->spacing_y = f;
        break;

    case P_display: {
        static const uint8_t vals_[] = { D_NONE, D_BLOCK, D_INLINE, D_INLINE_BLOCK, D_LIST_ITEM, D_TABLE, D_INLINE_TABLE, D_ROW_GROUP, D_ROW_GROUP,
            D_ROW_GROUP, D_ROW, D_CELL, D_CAPTION, D_COLUMN, D_COLUMN, D_FLEX, D_INLINE_FLEX, D_GRID, D_GRID, D_CONTENTS, D_BLOCK, D_FLEX, D_FLEX, D_INLINE_FLEX, D_INLINE, D_BLOCK };
        PICK(st->display, "none", "block", "inline", "inline-block", "list-item", "table", "inline-table", "table-row-group", "table-header-group",
             "table-footer-group", "table-row", "table-cell", "table-caption", "table-column", "table-column-group", "flex", "inline-flex", "grid",
             "inline-grid", "contents", "flow-root", "-webkit-box", "-ms-flexbox", "-webkit-inline-box", "ruby", "block flow");
        break;
    }
    case P_position: {
        static const uint8_t vals_[] = { POS_STATIC, POS_RELATIVE, POS_ABSOLUTE, POS_FIXED, POS_RELATIVE, POS_RELATIVE };
        PICK(st->position, "static", "relative", "absolute", "fixed", "sticky", "-webkit-sticky");
        st->sticky = istr(v, "sticky") != 0;
        break;
    }
    case P_float: {
        static const uint8_t vals_[] = { FL_NONE, FL_LEFT, FL_RIGHT, FL_LEFT, FL_RIGHT };
        PICK(st->flt, "none", "left", "right", "inline-start", "inline-end");
        break;
    }
    case P_clear: {
        static const uint8_t vals_[] = { FL_NONE, FL_LEFT, FL_RIGHT, FL_BOTH, FL_LEFT, FL_RIGHT };
        PICK(st->clear, "none", "left", "right", "both", "inline-start", "inline-end");
        break;
    }
    case P_overflow: case P_overflow_x: case P_overflow_y: {
        static const uint8_t vals_[] = { OV_VISIBLE, OV_HIDDEN, OV_HIDDEN, OV_SCROLL, OV_SCROLL };
        if (!token(&v, t, sizeof(t))) break;
        v = t;
        PICK(st->overflow, "visible", "hidden", "clip", "auto", "scroll");
        break;
    }
    case P_clip: if (istr(v, "rect(")) { if (istr(v, "1px") || !istr(v, "auto")) st->opacity = 0; } break; /* "visually hidden" idiom */
    case P_clip_path:
        if (istr(v, "inset(50%") || istr(v, "inset(100%")) st->opacity = 0;
        else if (node->in_svg && istarts(v, "url(")) svg_style(c)->clip = url_id(c, v);
        break;
    case P_box_shadow: case P__webkit_box_shadow: st->shadow = shadows(c, v); break;
    case P_text_shadow: st->text_shadow = shadows(c, v); break;
    case P_transform: case P__webkit_transform: if (!node->in_svg) transform(c, v); break;
    case P_translate: {
        Len a = { 0, 0, L_LEN }, b = { 0, 0, L_LEN };
        if (token(&v, t, sizeof(t))) (void)parse_len(c, t, &a);
        if (token(&v, t, sizeof(t))) (void)parse_len(c, t, &b);
        st->tx = a; st->ty = b;
        break;
    }
    case P_mask: case P__webkit_mask: mask(c, v); break;
    case P_mask_image: case P__webkit_mask_image: {
        const char *keep = st->bg_url;
        const Grad *kg = st->grads;
        if (ieq(v, "none")) { st->mask_url = 0; break; }
        if (!istarts(v, "url(") || strlen(v) > 30000) break;
        bg_image(c, v);
        st->mask_url = st->bg_url;
        st->bg_url = keep;
        st->grads = kg;
        break;
    }
    case P_box_sizing: st->border_box = ieq(v, "border-box"); break;
    case P_opacity: st->opacity = fmin2(fmax2(parse_num(c, v, 1), 0), 1); break;
    case P_z_index: if (ieq(v, "auto")) { st->has_z = 0; st->z = 0; } else { st->has_z = 1; int neg = *v == '-', z = 0; for (const char *k = v + neg; is_digit(*k) && z < 100000; ++k) z = z * 10 + (*k - '0'); st->z = neg ? -z : z; } break;
    case P_order: st->order = atoi(v); break;
    case P_vertical_align: {
        static const char *const nm[] = { "baseline", "top", "middle", "bottom", "sub", "super", "text-top", "text-bottom", 0 };
        static const uint8_t vals[] = { VA_BASELINE, VA_TOP, VA_MIDDLE, VA_BOTTOM, VA_SUB, VA_SUPER, VA_TOP, VA_BOTTOM };
        int r = pick(v, nm, vals);
        if (r >= 0) st->valign = (uint8_t)r;
        else if (parse_len(c, v, &l) && l.kind == L_LEN) { st->valign = VA_LENGTH; st->valign_px = l.px + l.pct * st->font_px * 1.2f; }
        break;
    }
    case P_content: st->content = content_str(c, node, v); break;
    case P_aspect_ratio: {
        const char *p = v;
        if (istarts(p, "auto")) p += 4;
        while (is_ws(*p)) ++p;
        double a = num_parse(&p), b = 1;
        while (is_ws(*p)) ++p;
        if (*p == '/') { ++p; while (is_ws(*p)) ++p; b = num_parse(&p); }
        st->aspect = (a > 0 && b > 0) ? (float)(a / b) : 0;
        break;
    }

    case P_width: if (parse_len(c, v, &l)) st->w = l.kind == L_NONE ? (Len){ 0, 0, L_AUTO } : l; break;
    case P_height: if (parse_len(c, v, &l)) st->h = l.kind == L_LEN ? l : (Len){ 0, 0, L_AUTO }; break;
    case P_min_width: if (parse_len(c, v, &l)) st->min_w = l; break;
    case P_min_height: if (parse_len(c, v, &l)) st->min_h = l; break;
    case P_max_width: if (parse_len(c, v, &l)) st->max_w = l; break;
    case P_max_height: if (parse_len(c, v, &l)) st->max_h = l; break;

    case P_margin: sides(c, v, st->m, 1); break;
    case P_padding: sides(c, v, st->p, 0); break;
    case P_inset: sides(c, v, st->inset, 1); break;
#define SIDE(name, arr, i, au) case name: if (parse_len(c, v, &l) && (l.kind == L_LEN || (au && l.kind == L_AUTO))) st->arr[i] = l; break;
    SIDE(P_margin_top, m, 0, 1) SIDE(P_margin_right, m, 1, 1) SIDE(P_margin_bottom, m, 2, 1) SIDE(P_margin_left, m, 3, 1)
    SIDE(P_margin_block_start, m, 0, 1) SIDE(P_margin_inline_end, m, 1, 1) SIDE(P_margin_block_end, m, 2, 1) SIDE(P_margin_inline_start, m, 3, 1)
    SIDE(P_padding_top, p, 0, 0) SIDE(P_padding_right, p, 1, 0) SIDE(P_padding_bottom, p, 2, 0) SIDE(P_padding_left, p, 3, 0)
    SIDE(P_padding_block_start, p, 0, 0) SIDE(P_padding_inline_end, p, 1, 0) SIDE(P_padding_block_end, p, 2, 0) SIDE(P_padding_inline_start, p, 3, 0)
    SIDE(P_top, inset, 0, 1) SIDE(P_right, inset, 1, 1) SIDE(P_bottom, inset, 2, 1) SIDE(P_left, inset, 3, 1)
    SIDE(P_inset_inline_end, inset, 1, 1) SIDE(P_inset_inline_start, inset, 3, 1)
    case P_margin_inline: case P_margin_block: case P_padding_inline: case P_padding_block: {
        int x = prop == P_margin_inline || prop == P_padding_inline, mar = prop == P_margin_inline || prop == P_margin_block;
        Len o[4] = { { 0, 0, L_LEN }, { 0, 0, L_LEN }, { 0, 0, L_LEN }, { 0, 0, L_LEN } }, *d = mar ? st->m : st->p;
        sides(c, v, o, mar);
        d[x ? 3 : 0] = o[0];
        d[x ? 1 : 2] = o[1];
        break;
    }

    case P_border: border(c, v, 15); break;
    case P_border_top: case P_border_block_start: border(c, v, 1); break;
    case P_border_right: case P_border_inline_end: border(c, v, 2); break;
    case P_border_bottom: case P_border_block_end: border(c, v, 4); break;
    case P_border_left: case P_border_inline_start: border(c, v, 8); break;
    case P_border_inline: border(c, v, 10); break;
    case P_border_block: border(c, v, 5); break;
    case P_border_width: case P_border_style: case P_border_color: {
        static const uint8_t map[4][4] = { { 0, 0, 0, 0 }, { 0, 1, 0, 1 }, { 0, 1, 2, 1 }, { 0, 1, 2, 3 } };
        char x[4][96];
        int n = 0;
        while (n < 4 && token(&v, x[n], sizeof(x[0]))) ++n;
        for (int i = 0; n && i < 4; ++i) {
            const char *y = x[map[n - 1][i]];
            if (prop == P_border_width) { if (border_width(c, y, &f)) st->bw[i] = f; }
            else if (prop == P_border_style) { int r = border_style(y); if (r >= 0) { st->bs[i] = (uint8_t)r; } }
            else if (parse_color(y, st->color, &col)) st->bc[i] = col;
        }
        break;
    }
    case P_border_top_width: if (border_width(c, v, &f)) st->bw[0] = f; break;
    case P_border_right_width: if (border_width(c, v, &f)) st->bw[1] = f; break;
    case P_border_bottom_width: if (border_width(c, v, &f)) st->bw[2] = f; break;
    case P_border_left_width: if (border_width(c, v, &f)) st->bw[3] = f; break;
    case P_border_top_style: case P_border_right_style: case P_border_bottom_style: case P_border_left_style: {
        int i = prop == P_border_top_style ? 0 : prop == P_border_right_style ? 1 : prop == P_border_bottom_style ? 2 : 3, r = border_style(v);
        if (r >= 0) st->bs[i] = (uint8_t)r;
        break;
    }
    case P_border_top_color: if (parse_color(v, st->color, &col)) st->bc[0] = col; break;
    case P_border_right_color: if (parse_color(v, st->color, &col)) st->bc[1] = col; break;
    case P_border_bottom_color: if (parse_color(v, st->color, &col)) st->bc[2] = col; break;
    case P_border_left_color: if (parse_color(v, st->color, &col)) st->bc[3] = col; break;
    case P_border_radius: case P_border_top_left_radius:
        if (token(&v, t, sizeof(t)) && parse_len(c, t, &l) && l.kind == L_LEN) st->radius = l.pct > 0 ? 10000 : l.px;
        break;

    case P_background: background(c, v); break;
    case P_background_color: if (parse_color(v, st->color, &col)) st->bg = col; break;
    case P_background_image:
        if (strlen(v) < 30000) {
            const char *e = v + strlen(v);
            st->bg_url = 0;
            st->grads = 0;
            while (v < e) {
                const char *q = scan_to(v, e, ",");
                char *one = trimmed(c->s->sa, v, q);
                if (!istarts(one, "url(") || !st->bg_url) bg_image(c, one);
                v = q < e ? q + 1 : e;
            }
        }
        break;
    case P_mask_repeat: case P__webkit_mask_repeat: case P_background_repeat: { int r = token(&v, t, sizeof(t)) ? bg_repeat(t) : -1; if (r >= 0) st->bg_repeat = (uint8_t)r; break; }
    case P_mask_position: case P__webkit_mask_position: case P_background_position: bg_position(c, v); break;
    case P_mask_size: case P__webkit_mask_size: case P_background_size:
        for (int n = 0; token(&v, t, sizeof(t)) && *t != ',' && bg_size(c, t, n); ++n) {}
        break;

    case P_flex: {
        float g = 1, sh = 1;
        Len b = { 0, 0, L_LEN };
        int n = 0;
        if (ieq(v, "none")) { st->grow = st->shrink = 0; st->basis = (Len){ 0, 0, L_AUTO }; break; }
        if (ieq(v, "auto")) { st->grow = st->shrink = 1; st->basis = (Len){ 0, 0, L_AUTO }; break; }
        while (token(&v, t, sizeof(t))) {
            const char *p = t;
            double x = num_parse(&p);
            if (p != t && !*p && n < 2) { if (n++) sh = (float)x; else g = (float)x; }
            else if (parse_len(c, t, &l)) { b = l; if (!n) g = 1; }
        }
        st->grow = g; st->shrink = sh; st->basis = b;
        break;
    }
    case P_flex_grow: st->grow = parse_num(c, v, 0); break;
    case P_flex_shrink: st->shrink = parse_num(c, v, 1); break;
    case P_flex_basis: if (parse_len(c, v, &l)) st->basis = l; else if (ieq(v, "content")) st->basis = (Len){ 0, 0, L_AUTO }; break;
    case P_flex_direction: case P_flex_flow: case P_flex_wrap:
        while (token(&v, t, sizeof(t))) {
            if (istarts(t, "row")) st->fdir = istr(t, "reverse") ? 2 : 0;
            else if (istarts(t, "column")) st->fdir = istr(t, "reverse") ? 3 : 1;
            else if (ieq(t, "nowrap")) st->fwrap = 0;
            else if (istarts(t, "wrap")) st->fwrap = 1;
        }
        break;
    case P_justify_content: st->justify = (uint8_t)alignment(v); break;
    case P_align_items: st->items = (uint8_t)alignment(v); break;
    case P_align_self: st->self = (uint8_t)alignment(v); break;
    case P_align_content: st->content_al = (uint8_t)alignment(v); break;
    case P_justify_items: st->justify_items = (uint8_t)alignment(v); break;
    case P_justify_self: st->justify_self = (uint8_t)alignment(v); break;
    case P_place_content: place2(v, &st->content_al, &st->justify); break;
    case P_place_items: place2(v, &st->items, &st->justify_items); break;
    case P_place_self: place2(v, &st->self, &st->justify_self); break;
    case P_gap: case P_grid_gap:
        if (token(&v, t, sizeof(t)) && parse_px(c, t, &f)) st->gap_x = st->gap_y = f;
        if (token(&v, t, sizeof(t)) && parse_px(c, t, &f)) st->gap_x = f;
        break;
    case P_column_gap: case P_grid_column_gap: if (parse_px(c, v, &f)) st->gap_x = f; break;
    case P_row_gap: case P_grid_row_gap: if (parse_px(c, v, &f)) st->gap_y = f; break;

    case P_grid_template_columns: st->cols = tracks(c, v); break;
    case P_grid_template_rows: st->rows = tracks(c, v); break;
    case P_grid_template_areas: st->areas = ieq(v, "none") ? 0 : areas(c, v); break;
    case P_grid_template: case P_grid: {
        const char *e = v + strlen(v), *sl = scan_to(v, e, "/");
        if (ieq(v, "none")) { st->cols = st->rows = 0; st->areas = 0; break; }
        if (sl < e) st->cols = tracks(c, sl + 1);
        if (strchr(v, '"') || strchr(v, '\'')) st->areas = areas(c, v);
        else st->rows = tracks(c, ar_strn(c->s->sa, v, (size_t)(sl - v)));
        break;
    }
    case P_grid_area: {
        const char *e = v + strlen(v), *q = scan_to(v, e, "/");
        if (q == e) { grid_line(v, &st->row_a, &st->row_span, &st->area); break; }
        for (int i = 0; i < 4 && v < e; ++i) {
            q = scan_to(v, e, "/");
            char *x = trimmed(c->s->sa, v, q);
            grid_line(x, i == 0 ? &st->row_a : i == 1 ? &st->col_a : i == 2 ? &st->row_b : &st->col_b, (i & 1) ? &st->col_span : &st->row_span, 0);
            v = q < e ? q + 1 : e;
        }
        break;
    }
    case P_grid_column: grid_pair(v, &st->col_a, &st->col_b, &st->col_span); if (!is_digit(*v) && *v != '-' && !istarts(v, "span") && !strchr(v, '/')) grid_line(v, &st->col_a, &st->col_span, &st->area); break;
    case P_grid_row: grid_pair(v, &st->row_a, &st->row_b, &st->row_span); break;
    case P_grid_column_start: grid_line(v, &st->col_a, &st->col_span, 0); break;
    case P_grid_column_end: grid_line(v, &st->col_b, &st->col_span, 0); break;
    case P_grid_row_start: grid_line(v, &st->row_a, &st->row_span, 0); break;
    case P_grid_row_end: grid_line(v, &st->row_b, &st->row_span, 0); break;
    default: if (prop >= P_fill && prop <= P_text_anchor) svg_prop(c, prop, v); break;
    }
}

/* --- Media and support queries --- */
static int media_one(Sheet *s, const char *p, const char *e)
{
    int neg = 0, ok = 1;
    p = skip_ws(p, e);
    while (p < e) {
        p = skip_ws(p, e);
        if (p >= e) break;
        if (*p == '(') {
            const char *q = scan_to(p + 1, e, ")");
            const char *b = skip_ws(p + 1, q), *colon = b;
            int inner_neg = 0;
            if (istarts(b, "not") && (is_ws(b[3]) || b[3] == '(')) { inner_neg = 1; b = skip_ws(b + 3, q); }
            if (*b == '(') { ok &= media_one(s, b, q) ^ inner_neg; p = q < e ? q + 1 : e; continue; }
            while (colon < q && *colon != ':' && *colon != '<' && *colon != '>' && *colon != '=') ++colon;
            char f[40], val[64];
            size_t n = (size_t)(colon - b);
            while (n && is_ws(b[n - 1])) --n;
            if (n >= sizeof(f)) n = sizeof(f) - 1;
            memcpy(f, b, n); f[n] = '\0';
            Style st;
            memset(&st, 0, sizeof(st));
            Ctx c = { s, &st, 0, 16 };
            float vw = s->vw / s->zoom, vh = s->vh / s->zoom, zoom = s->zoom;
            int r = 0;
            s->zoom = 1;
            float px = 0;
            if (colon < q && *colon != ':') { /* range syntax: width >= 600px, or 400px <= width [<= 700px] */
                char op = *colon;
                int inc = colon[1] == '=';
                const char *rhs = skip_ws(colon + 1 + inc, q), *re = rhs;
                while (re < q && *re != '<' && *re != '>') ++re;
                n = (size_t)(re - rhs);
                while (n && is_ws(rhs[n - 1])) --n;
                if (n >= sizeof(val)) n = sizeof(val) - 1;
                memcpy(val, rhs, n); val[n] = '\0';
                int name_left = ieq(f, "width") || ieq(f, "height");
                const char *nm = name_left ? f : val;
                float have = ieq(nm, "height") ? vh : vw;
                float root = s->root_px; s->root_px = 16;
                if ((ieq(nm, "width") || ieq(nm, "height")) && parse_px(&c, name_left ? val : f, &px)) {
                    if (!name_left) op = op == '<' ? '>' : '<';
                    r = op == '<' ? (inc ? have <= px : have < px) : op == '>' ? (inc ? have >= px : have > px) : have == px;
                    if (r && re < q) {
                        int inc2 = re[1] == '=';
                        char *v2 = trimmed(s->a, re + 1 + inc2, q);
                        if (parse_px(&c, v2, &px)) r = *re == '<' ? (inc2 ? have <= px : have < px) : (inc2 ? have >= px : have > px);
                    }
                }
                s->root_px = root;
            } else {
                snprintf(val, sizeof(val), "%s", colon < q ? trimmed(s->a, colon + 1, q) : "");
                float root = s->root_px; s->root_px = 16; /* media queries use the initial font size */
                int has = val[0] && parse_px(&c, val, &px);
                s->root_px = root;
                if (ieq(f, "min-width")) r = has && vw >= px;
                else if (ieq(f, "max-width")) r = has && vw <= px;
                else if (ieq(f, "min-height")) r = has && vh >= px;
                else if (ieq(f, "max-height")) r = has && vh <= px;
                else if (ieq(f, "width")) r = !val[0] || (has && vw == px);
                else if (ieq(f, "orientation")) r = ieq(val, s->vw >= s->vh ? "landscape" : "portrait");
                else if (ieq(f, "prefers-color-scheme")) r = ieq(val, "light");
                else if (ieq(f, "prefers-reduced-motion")) r = !val[0] || ieq(val, "reduce");
                else if (ieq(f, "hover") || ieq(f, "any-hover")) r = ieq(val, "none");
                else if (ieq(f, "pointer") || ieq(f, "any-pointer")) r = !val[0] || ieq(val, "fine");
                else if (ieq(f, "color")) r = 1;
                else if (ieq(f, "scripting")) r = !val[0] ? g_js_on : ieq(val, g_js_on ? "enabled" : "none");
            }
            s->zoom = zoom;
            ok &= r ^ inner_neg;
            p = q < e ? q + 1 : e;
        } else {
            char t[32];
            size_t n = ident(&p, e, t, sizeof(t));
            if (!n) { ++p; continue; }
            if (ieq(t, "not")) neg = 1;
            else if (ieq(t, "or")) { if (ok) return !neg; ok = 1; }
            else if (ieq(t, "only") || ieq(t, "and") || ieq(t, "all") || ieq(t, "screen")) {}
            else ok = 0;
        }
    }
    return neg ? !ok : ok;
}

static int media_ok(Sheet *s, const char *p, const char *e)
{
    if (skip_ws(p, e) == e) return 1;
    while (p < e) {
        const char *q = scan_to(p, e, ",");
        if (media_one(s, p, q)) return 1;
        p = q < e ? q + 1 : e;
    }
    return 0;
}

static int supports_ok(const char *p, const char *e)
{
    int neg = 0, r = 1;
    p = skip_ws(p, e);
    while (p < e) {
        p = skip_ws(p, e);
        if (p >= e) break;
        if (*p == '(') {
            const char *q = scan_to(p + 1, e, ")"), *b = skip_ws(p + 1, q);
            int v;
            if (*b == '(' || istarts(b, "not")) v = supports_ok(b, q);
            else {
                char t[64];
                size_t n = ident(&b, q, t, sizeof(t));
                v = prop_find(hash_lc(t, n)) != P_NONE || (n > 2 && t[0] == '-' && t[1] == '-');
                if (istr(t, "display") && b < q) v = !(istr(b, "subgrid") && istr(b, "subgrid") < q);
            }
            r &= v ^ neg;
            neg = 0;
            p = q < e ? q + 1 : e;
        } else {
            char t[32];
            size_t n = ident(&p, e, t, sizeof(t));
            if (!n) { ++p; continue; }
            if (ieq(t, "not")) neg = 1;
            else if (ieq(t, "or")) { if (r) return 1; r = 1; }
            else if (ieq(t, "selector")) { const char *q = scan_to(p + 1, e, ")"); p = q < e ? q + 1 : e; r &= neg; neg = 0; }
        }
    }
    return r;
}

/* --- Rules --- */
static void font_face(Sheet *s, const char *p, const char *e, const char *base)
{
    FontFace f = { 0, 0, 400, 400, 0, 0, 0, 0, 0, 0 };
    int cnt = 0, same = 0, top = 0;
    while (p < e) {
        const char *q = scan_to(p, e, ";"), *k = skip_ws(p, q), *v = k;
        char name[40];
        size_t n = ident(&v, q, name, sizeof(name));
        v = skip_ws(v, q);
        if (n && v < q && *v == ':') {
            char *x = trimmed(s->a, v + 1, q);
            if (ieq(name, "font-family")) {
                while (*x == '"' || *x == '\'' || is_ws(*x)) ++x;
                size_t l = strlen(x);
                while (l && (x[l - 1] == '"' || x[l - 1] == '\'' || is_ws(x[l - 1]))) --l;
                f.name_h = hash_lc(x, l);
            } else if (ieq(name, "font-weight")) {
                const char *w = x;
                f.w0 = ieq(x, "bold") ? 700 : is_digit(*x) ? (uint16_t)atoi(x) : 400;
                while (*w && !is_ws(*w)) ++w;
                while (is_ws(*w)) ++w;
                f.w1 = is_digit(*w) ? (uint16_t)atoi(w) : f.w0;
            } else if (ieq(name, "font-style")) f.italic = istarts(x, "italic") || istarts(x, "oblique");
            else if (ieq(name, "unicode-range")) f.ranges = x;
            else if (ieq(name, "src")) {
                const char *xe = x + strlen(x), *best = 0;
                int rank = 0;
                for (const char *c = x; c < xe; ) {
                    const char *z = scan_to(c, xe, ",");
                    char *one = trimmed(s->a, c, z);
                    c = z < xe ? z + 1 : xe;
                    if (!istarts(one, "url(")) continue;
                    int r = istr(one, "woff2") ? 4 : istr(one, "woff") ? 3 : istr(one, "eot") || istr(one, ".svg") ? 0 : 2;
                    if (r > rank) { rank = r; best = one; }
                }
                if (best) {
                    const char *u = best + 4, *ue;
                    while (is_ws(*u) || *u == '"' || *u == '\'') ++u;
                    for (ue = u; *ue && *ue != ')' && *ue != '"' && *ue != '\''; ++ue) {}
                    if (istarts(u, "data:")) f.url = ar_strn(s->a, u, (size_t)(ue - u));
                    else {
                        char ref[URL_MAX], url[URL_MAX];
                        snprintf(ref, sizeof(ref), "%.*s", (int)(ue - u), u);
                        if (!url_resolve(url, base, ref)) f.url = ar_str(s->a, url);
                    }
                }
            }
        }
        p = q < e ? q + 1 : e;
    }
    if (!f.name_h || !f.url) return;
    for (FontFace *x = s->faces; x; x = x->next) { ++cnt; if (x->id > top) top = x->id; if (x->name_h == f.name_h) same = x->id; }
    if (cnt >= 200) return;
    f.id = same ? same : top + 1;                  /* one id per family */
    FontFace *n = (FontFace *)ar_alloc(s->a, sizeof(FontFace));
    f.next = s->faces;
    *n = f;
    s->faces = n;
}

static void add_selector(Sheet *s, Sel *x)
{
    const Comp *c = x->right;
    uint32_t h = c->id_h ? c->id_h * 3u : c->n_cls ? c->cls[0] * 5u : c->tag_h ? c->tag_h * 7u : 0;
    Sel **b = h ? &s->bucket[h % BUCKETS] : &s->any;
    x->next = *b;
    *b = x;
}

static void parse_rules(Sheet *s, const char *p, const char *e, const char *base, int origin)
{
    if (s->depth > 12) return;
    ++s->depth;
    while (p < e) {
        while (p < e && (is_ws(*p) || *p == ';' || *p == '}')) ++p;
        if (e - p >= 4 && !strncmp(p, "<!--", 4)) { p += 4; continue; }
        if (e - p >= 3 && !strncmp(p, "-->", 3)) { p += 3; continue; }
        if (p >= e) break;
        const char *q = scan_to(p, e, "{;");
        if (q < e && *q == ';' && *p != '@') { p = q + 1; continue; }
        const char *body = q < e ? q + 1 : e, *end = (q < e && *q == '{') ? scan_to(body, e, "}") : body;
        if (*p == '@') {
            char t[32];
            ++p;
            ident(&p, q, t, sizeof(t));
            if (ieq(t, "import") && g_css_import && origin && s->depth < 6) {
                const char *u = skip_ws(p, q), *ue;
                if (istarts(u, "url(")) { u += 4; u = skip_ws(u, q); }
                char qc = (*u == '"' || *u == '\'') ? *u++ : 0;
                ue = u;
                while (ue < q && (qc ? *ue != qc : (*ue != ')' && !is_ws(*ue)))) ++ue;
                const char *mq = ue;
                while (mq < q && (*mq == qc || *mq == ')' )) ++mq;
                char ref[URL_MAX], url[URL_MAX];
                snprintf(ref, sizeof(ref), "%.*s", (int)(ue - u), u);
                mq = skip_ws(mq, q);
                if (istarts(mq, "layer")) { mq += 5; if (*mq == '(') mq = scan_to(mq + 1, q, ")") + 1; }
                if (mq > q) mq = q;
                if (url_resolve(url, base, ref) == 0 && media_ok(s, mq, q)) {
                    size_t n = 0;
                    const char *css = g_css_import(url, &n);
                    if (css) css_add(s, css, n, url, origin);
                }
            } else if (ieq(t, "font-face") && q < e && origin) {
                font_face(s, body, end, base);
            } else if (q < e && *q == '{') {
                if (ieq(t, "media") ? media_ok(s, p, q) : ieq(t, "supports") ? supports_ok(p, q) : ieq(t, "layer"))
                    parse_rules(s, body, end, base, origin);
            }
            p = end < e ? (*q == '{' ? end + 1 : end) : e;
            continue;
        }
        if (q >= e) break;
        Sel *l = parse_selectors(s, p, q, 0);
        if (l) {
            Decl *d = parse_decls(s->a, body, end);
            int order = ++s->order;
            while (l) {
                Sel *nx = l->next;
                if (d && l->el != 255) { l->decls = d; l->origin = (uint8_t)origin; l->order = order; add_selector(s, l); }
                l = nx;
            }
            for (Decl *x = d; x; x = x->next) /* relative url() must be resolved against this file */
                if ((x->prop == P_background || x->prop == P_background_image || x->prop == P_mask || x->prop == P_mask_image || x->prop == P__webkit_mask ||
                     x->prop == P__webkit_mask_image) && istr(x->v, "url(") && strlen(x->v) < 4000) {
                    const char *u = istr(x->v, "url(") + 4, *ue = strchr(u, ')');
                    char ref[URL_MAX], url[URL_MAX];
                    if (!ue) continue;
                    while (is_ws(*u) || *u == '"' || *u == '\'') ++u;
                    const char *z = ue;
                    while (z > u && (is_ws(z[-1]) || z[-1] == '"' || z[-1] == '\'')) --z;
                    if (z - u >= URL_MAX - 1 || istarts(u, "data:")) continue;
                    snprintf(ref, sizeof(ref), "%.*s", (int)(z - u), u);
                    if (url_resolve(url, base, ref)) continue;
                    Buf b = {0};
                    buf_add(&b, x->v, (size_t)(istr(x->v, "url(") - x->v));
                    buf_str(&b, "url(\""); buf_str(&b, url); buf_str(&b, "\"");
                    buf_str(&b, ue);
                    x->v = ar_strn(s->a, b.p, b.len);
                    buf_free(&b);
                }
        }
        p = end < e ? end + 1 : e;
    }
    --s->depth;
}

void css_add(Sheet *s, const char *text, size_t n, const char *base, int origin)
{
    char *t = (char *)ar_alloc(s->a, n + 1), *w = t;
    const char *p = text, *e = text + n;
    while (p < e) { /* drop comments, keep strings */
        if (*p == '"' || *p == '\'') { const char *q = skip_str(p, e); memcpy(w, p, (size_t)(q - p)); w += q - p; p = q; continue; }
        if (p[0] == '/' && p + 1 < e && p[1] == '*') {
            p += 2;
            while (p < e && !(p[0] == '*' && p + 1 < e && p[1] == '/')) ++p;
            p = p < e ? p + 2 : e;
            *w++ = ' ';
            if (w > t + 1 && is_ws(w[-2])) --w;
            continue;
        }
        *w++ = *p ? *p : ' ';
        ++p;
    }
    *w = '\0';
    parse_rules(s, t, w, ar_str(s->a, base ? base : ""), origin);
}

static const char UA_CSS[] =
"html,body,div,p,h1,h2,h3,h4,h5,h6,ul,ol,dl,dt,dd,form,fieldset,legend,pre,blockquote,address,article,aside,details,summary,dialog,"
"figure,figcaption,footer,header,main,menu,nav,section,search,hr,center,optgroup,option,hgroup,dir,noscript,frameset,noframes,xmp,marquee{display:block}"
"head,script,style,title,meta,link,base,template,param,source,track,area,datalist,noembed,[hidden],dialog:not([open]),audio:not([controls]),rp{display:none}"
"li{display:list-item}table{display:table;border-spacing:2px;line-height:normal}thead,tbody,tfoot{display:table-row-group}tr{display:table-row}"
"td,th{display:table-cell;padding:1px;vertical-align:middle}caption{display:table-caption;text-align:center}col,colgroup{display:table-column}"
"th{font-weight:bold;text-align:center}body{margin:8px}p,dl,menu,dir{margin:1em 0}ul,ol,menu,dir{margin:1em 0;padding-left:40px}"
"ul{list-style-type:disc}ol{list-style-type:decimal}ul ul{list-style-type:circle}ul ul ul{list-style-type:square}ul ul,ul ol,ol ul,ol ol{margin:0}"
"h1{font-size:2em;margin:.67em 0;font-weight:bold}h2{font-size:1.5em;margin:.83em 0;font-weight:bold}h3{font-size:1.17em;margin:1em 0;font-weight:bold}"
"h4{margin:1.33em 0;font-weight:bold}h5{font-size:.83em;margin:1.67em 0;font-weight:bold}h6{font-size:.67em;margin:2.33em 0;font-weight:bold}"
"b,strong{font-weight:bold}i,em,cite,var,dfn,address{font-style:italic}u,ins{text-decoration:underline}s,strike,del{text-decoration:line-through}"
"small{font-size:.83em}big{font-size:1.17em}sub{vertical-align:sub;font-size:.8em}sup{vertical-align:super;font-size:.8em}"
"pre,code,kbd,samp,tt,xmp{font-family:monospace;font-size:.875em}pre code,pre kbd,pre samp,pre tt{font-size:1em}pre,xmp{white-space:pre;margin:1em 0}"
"blockquote{margin:1em 40px}figure{margin:1em 40px}dd{margin-left:40px}center{text-align:-webkit-center}hr{border:1px solid #a2a9b1;border-width:1px 0 0;margin:.5em 0}"
"a:link{color:#0645ad;text-decoration:underline}mark{background:#ff0;color:#000}q::before{content:open-quote}q::after{content:close-quote}"
"img,svg,video,canvas,iframe,object,embed,audio{display:inline-block}picture,label{display:inline}nobr{white-space:nowrap}"
"fieldset{border:1px solid #a2a9b1;padding:.4em .75em .6em;margin:0 2px}legend{padding:0 2px}summary{font-weight:bold}"
"details:not([open])>:not(summary){display:none}summary::before{content:\"\\25B8  \"}details[open]>summary::before{content:\"\\25BE  \"}"
"input,button,select,textarea{display:inline-block;font-size:14px;line-height:normal;color:#202122;text-align:left;box-sizing:border-box;letter-spacing:0;text-transform:none;white-space:nowrap;margin:0}"
"input,select,textarea{background:#fff;border:1px solid #8a929c;padding:3px 6px;border-radius:2px}textarea{white-space:pre-wrap;font-family:monospace}"
"input[type=submit],input[type=button],input[type=reset],button{background:#eaecf0;border:1px solid #a2a9b1;padding:4px 12px;border-radius:3px;text-align:center}"
"button{white-space:normal}input[type=checkbox],input[type=radio]{padding:0;margin:3px;width:14px;height:14px}input[type=radio]{border-radius:7px}"
"input[type=hidden]{display:none!important}input[type=image]{background:none;border:0;padding:0}select{padding-right:20px}";

Sheet *css_new(Arena *a, float vw, float vh, float zoom, int svg_only)
{
    Sheet *s = (Sheet *)ar_alloc(a, sizeof(Sheet));
    s->a = a;
    s->vw = vw;
    s->vh = vh;
    s->sa = a;
    s->zoom = zoom;
    s->root_px = 16 * zoom;
    props_init();
    if (svg_only) css_add(s, "style,title,desc,metadata,script{display:none}", 46, "", 0);
    else {
        css_add(s, UA_CSS, sizeof(UA_CSS) - 1, "", 0);
        if (g_js_on) css_add(s, "noscript{display:none}", 22, "", 0);
    }
    return s;
}

void css_arena(Sheet *s, Arena *styles) { s->sa = styles; }
FontFace *css_faces(Sheet *s) { return s->faces; }
int css_color(const char *v, uint32_t cur, uint32_t *out) { return parse_color(v, cur, out); }
int css_media(Sheet *s, const char *q) { return media_ok(s, q, q + strlen(q)); }
int css_supports(const char *q) { return supports_ok(q, q + strlen(q)); }

/* --- Cascade --- */
#define INHERITED offsetof(Style, display)

static void style_defaults(Style *st)
{
    st->display = D_INLINE;
    st->opacity = 1;
    st->shrink = 1;
    st->bg_repeat = 3;
    st->bg_x.kind = st->bg_y.kind = L_LEN;
    st->max_w.kind = st->max_h.kind = L_NONE;
    st->col_span = st->row_span = 1;
    for (int i = 0; i < 4; ++i) { st->m[i].kind = st->p[i].kind = L_LEN; st->bw[i] = 3; st->bc[i] = 1; } /* 1 = use color */
}

Style *css_anon(Arena *a, const Style *parent, int display)
{
    Style *st = (Style *)ar_alloc(a, sizeof(Style));
    memcpy(st, parent, INHERITED);
    style_defaults(st);
    for (int i = 0; i < 4; ++i) st->bw[i] = 0;
    st->display = (uint8_t)display;
    return st;
}

static int by_weight(const void *x, const void *y)
{
    const Sel *a = (const Sel *)x, *b = (const Sel *)y;
    if (a->origin != b->origin) return a->origin - b->origin;
    if (a->spec != b->spec) return a->spec < b->spec ? -1 : 1;
    return a->order - b->order;
}

#define MAX_MATCH 1024
static int gather(Sheet *s, const Node *n, Sel **out, int *has_pseudo)
{
    int cnt = 0;
    uint32_t keys[40];
    int nk = 0;
    if (n->id_h) keys[nk++] = n->id_h * 3u;
    for (int i = 0; i < n->n_cls && nk < 38; ++i) keys[nk++] = n->cls_h[i] * 5u;
    keys[nk++] = n->name_h * 7u;
    for (int k = -1; k < nk; ++k) {
        if (k >= 0) { int dup = 0; for (int j = 0; j < k; ++j) dup |= keys[j] % BUCKETS == keys[k] % BUCKETS; if (dup) continue; }
        for (Sel *x = k < 0 ? s->any : s->bucket[keys[k] % BUCKETS]; x; x = x->next)
            if (cnt < MAX_MATCH && match_sel(x->right, n)) { out[cnt++] = x; if (x->el) *has_pseudo |= x->el; }
    }
    sort_ptrs((void **)out, cnt, by_weight);
    return cnt;
}

static void hint(Ctx *c, const Node *n, int prop, const char *v, int len)
{
    char t[64];
    if (!v || !*v || strlen(v) > 40) return;
    const char *p = v;
    if (len) {
        double x = num_parse(&p);
        if (p == v || x < 0) return;
        snprintf(t, sizeof(t), *p == '%' ? "%d%%" : "%dpx", (int)x);
        v = t;
    } else if (prop == P_color || prop == P_background_color) {
        uint32_t col;
        if (!parse_color(v, 0, &col)) { snprintf(t, sizeof(t), "#%s", v); v = t; }
    }
    apply(c, n, prop, v);
}

static void hints(Ctx *c, const Node *n)
{
    int g = n->tag;
    const char *v;
    if (n->in_svg || g == T_svg) {
        for (const Attr *a = n->attrs; a; a = a->next) {
            int p = prop_find(hash_n(a->name, strlen(a->name)));
            if (p && SVG_ATTR(p) && p != P_font_size && a->value[0]) apply(c, n, p, a->value);
        }
        if (n->in_svg) return;
        if ((v = attr(n, "width")) != 0 && is_digit(*v)) hint(c, n, P_width, v, 1);
        if ((v = attr(n, "height")) != 0 && is_digit(*v)) hint(c, n, P_height, v, 1);
    }
    if (g == T_img || g == T_table || g == T_td || g == T_th || g == T_col || g == T_iframe || g == T_video || g == T_canvas || g == T_object || g == T_embed || g == T_hr) {
        hint(c, n, P_width, attr(n, "width"), 1);
        if (g != T_table && g != T_hr) hint(c, n, P_height, attr(n, "height"), 1);
    }
    if (g == T_body || g == T_table || g == T_tr || g == T_td || g == T_th || g == T_tbody || g == T_thead) hint(c, n, P_background_color, attr(n, "bgcolor"), 0);
    if (g == T_body) hint(c, n, P_color, attr(n, "text"), 0);
    if (g == T_font) {
        hint(c, n, P_color, attr(n, "color"), 0);
        if ((v = attr(n, "face")) != 0) font_family(c->s, c->st, v);
    }
    if ((v = attr(n, "align")) != 0) {
        if (g == T_img || g == T_table || g == T_iframe || g == T_object) {
            if (ieq(v, "left") || ieq(v, "right")) apply(c, n, P_float, v);
            else if (ieq(v, "center") && g == T_table) c->st->m[1].kind = c->st->m[3].kind = L_AUTO;
        } else if (g == T_div || g == T_p || g == T_td || g == T_th || g == T_tr || g == T_tbody || g == T_thead || (g >= T_h1 && g <= T_h6) || g == T_caption) {
            apply(c, n, P_text_align, v);
        }
    }
    if (g == T_td || g == T_th || g == T_tr) hint(c, n, P_vertical_align, attr(n, "valign"), 0);
    if ((g == T_td || g == T_th) && attr(n, "nowrap")) c->st->ws = WS_NOWRAP;
    if (g == T_table) {
        if ((v = attr(n, "border")) != 0 && atoi(v) > 0) border(c, "1px solid #888", 15);
        if ((v = attr(n, "cellspacing")) != 0) c->st->spacing_x = c->st->spacing_y = (float)atoi(v) * c->s->zoom;
    }
    if (g == T_td || g == T_th) {
        const Node *t = n->parent;
        while (t && t->tag != T_table) t = t->parent;
        if (t && (v = attr(t, "cellpadding")) != 0) for (int i = 0; i < 4; ++i) c->st->p[i] = (Len){ (float)atoi(v) * c->s->zoom, 0, L_LEN };
        if (t && (v = attr(t, "border")) != 0 && atoi(v) > 0) border(c, "1px solid #888", 15);
    }
    if (g == T_ol && (v = attr(n, "type")) != 0)
        c->st->list_style = *v == 'a' ? LS_LALPHA : *v == 'A' ? LS_UALPHA : *v == 'i' ? LS_LROMAN : *v == 'I' ? LS_UROMAN : LS_DECIMAL;
}

static void each_decl(Ctx *c, const Node *n, Sel **m, int cnt, int el, const Decl *inl, int pass)
{
    /* pass 0: custom properties, 1: font size, 2: everything else */
    for (int imp = 0; imp < 2; ++imp) {
        int hinted = el != 0 || imp;
        for (int i = 0; i <= cnt; ++i) {
            if (!hinted && (i == cnt || m[i]->origin == 1)) {
                hinted = 1;
                const char *sz = n->tag == T_font ? attr(n, "size") : 0;
                if (pass == 1 && sz) {
                    static const float px[8] = { 10, 10, 13, 16, 18, 24, 32, 48 };
                    int k = (*sz == '+' || *sz == '-') ? 3 + atoi(*sz == '+' ? sz + 1 : sz) : atoi(sz);
                    c->st->font_px = px[k < 1 ? 1 : k > 7 ? 7 : k] * c->s->zoom;
                }
                if (pass == 1 && (n->in_svg || n->tag == T_svg) && (sz = attr(n, "font-size")) != 0) {
                    const char *q = sz;
                    float px;
                    double x = num_parse(&q);
                    if (q != sz && !*q) c->st->font_px = (float)x * c->s->zoom;
                    else if (font_size(c, sz, &px)) c->st->font_px = px;
                }
                if (pass == 2) hints(c, n);
            }
            if (i < cnt && m[i]->el != el) continue;
            for (const Decl *d = i < cnt ? m[i]->decls : inl; d; d = d->next) {
                if (d->important != imp) continue;
                if ((pass == 0) != (d->prop == P_CUSTOM)) continue;
                int is_font = d->prop == P_font_size || d->prop == P_font;
                if (pass == 1 && !is_font) continue;
                if (pass == 2 && d->prop == P_font_size) continue;
                if (pass == 0) {
                    Var *v = (Var *)ar_alloc(c->s->sa, sizeof(Var));
                    v->h = d->h;
                    v->value = d->v;
                    if (istr(d->v, "var(")) { /* resolve now, so that it inherits as computed */
                        Buf b = {0};
                        v->value = expand(c->st, d->v, &b, 0) ? ar_strn(c->s->sa, b.p ? b.p : "", b.len) : 0;
                        buf_free(&b);
                    } else if (ieq(d->v, "initial")) v->value = 0;
                    v->next = (Var *)(uintptr_t)c->st->vars;
                    c->st->vars = v;
                    continue;
                }
                const char *v = d->v;
                Buf b = {0};
                if (istr(v, "var(")) {
                    if (!expand(c->st, v, &b, 0)) { buf_free(&b); continue; }
                    v = b.p ? b.p : "";
                    while (is_ws(*v)) ++v;
                    while (b.len && is_ws(b.p[b.len - 1])) b.p[--b.len] = '\0';
                }
                if (pass == 1) {
                    float px;
                    if (d->prop == P_font) font_short(c, v, 1);
                    else if (ieq(v, "inherit") || ieq(v, "unset")) c->st->font_px = c->parent ? c->parent->font_px : 16 * c->s->zoom;
                    else if (ieq(v, "initial")) c->st->font_px = 16 * c->s->zoom;
                    else if (font_size(c, v, &px)) c->st->font_px = px;
                } else if (d->prop == P_font) {
                    if (!ieq(v, "inherit")) font_short(c, v, 0);
                } else {
                    apply(c, n, d->prop, v);
                }
                buf_free(&b);
            }
        }
    }
}

static Style *compute(Sheet *s, const Node *n, const Style *parent, Sel **m, int cnt, int el, const Decl *inl)
{
    Style *st = (Style *)ar_alloc(s->sa, sizeof(Style));
    if (parent) memcpy(st, parent, INHERITED);
    else { st->color = 0xFF202122u; st->font_px = 16 * s->zoom; st->line_h = -1.2f; st->list_style = LS_DISC; st->weight = 400; }
    style_defaults(st);
    Ctx c = { s, st, parent, parent ? parent->font_px : 16 * s->zoom };
    each_decl(&c, n, m, cnt, el, inl, 0);
    each_decl(&c, n, m, cnt, el, inl, 1);
    if (st->font_px > 400 * s->zoom) st->font_px = 400 * s->zoom;
    c.em = st->font_px;
    if (!parent) s->root_px = st->font_px > 0 ? st->font_px : 16 * s->zoom;
    if (st->svg && st->svg->clip) (void)svg_style(&c);
    each_decl(&c, n, m, cnt, el, inl, 2);
    for (int i = 0; i < 4; ++i) {
        if (!st->bs[i]) st->bw[i] = 0;
        if (st->bc[i] == 1) st->bc[i] = st->color;
        if (st->bw[i] > 0 && st->bw[i] < 1) st->bw[i] = 1;
    }
    if (st->position >= POS_ABSOLUTE) st->flt = 0;
    if (st->position >= POS_ABSOLUTE || st->flt) {
        if (st->display == D_INLINE || st->display == D_INLINE_BLOCK || (st->display >= D_ROW_GROUP && st->display <= D_COLUMN)) st->display = D_BLOCK;
        else if (st->display == D_INLINE_FLEX) st->display = D_FLEX;
        else if (st->display == D_INLINE_TABLE) st->display = D_TABLE;
    }
    return st;
}

void css_style_tree(Sheet *s, Doc *d)
{
    Sel **m = (Sel **)xmalloc(MAX_MATCH * sizeof(Sel *));
    for (Node *n = d->root; n; ) {
        if (!n->is_text) {
            const Style *pa = n->parent ? n->parent->style : 0;
            if (pa && pa->display == D_NONE && !n->in_svg) { /* hidden SVG can still be shown by <use> */
                n->style = n->parent->style;
                n->before = n->after = 0;
            } else {
                int pseudo = 0, cnt = gather(s, n, m, &pseudo);
                const char *in = attr(n, "style");
                const Decl *inl = in ? parse_decls(s->sa, in, in + strlen(in)) : 0;
                n->style = compute(s, n, pa, m, cnt, 0, inl);
                n->before = n->after = 0;
                if (pseudo & 1) { Style *x = compute(s, n, n->style, m, cnt, 1, 0); if (x->content && x->display) n->before = x; }
                if (pseudo & 2) { Style *x = compute(s, n, n->style, m, cnt, 2, 0); if (x->content && x->display) n->after = x; }
            }
        }
        n = node_next(n, d->root);
    }
    free(m);
}

int css_matches(Sheet *s, const Node *n, const char *sel)
{
    /* The last selector is kept: loops ask for the same one again and again */
    static char last[256];
    static Sheet *owner;
    static Sel *list;
    if (owner != s || strcmp(last, sel) || strlen(sel) >= sizeof(last)) {
        char *t = ar_str(s->a, sel);
        list = parse_selectors(s, t, t + strlen(t), 0);
        owner = s;
        snprintf(last, sizeof(last), "%s", sel);
    }
    if (!list) return -1;
    return match_any(list, n);
}
