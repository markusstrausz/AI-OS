#ifndef AIOS_TEXTEDIT_H
#define AIOS_TEXTEDIT_H

/* Text editing shared by the C-IDE and the text editor in the kernel and by Writer
 * and HTML Studio in user space: cursor, selection, undo/redo, mouse, scrolling.
 * The includer supplies memory and string functions first:
 *   TE_ALLOC(n) TE_FREE(p) TE_MOVE(d,s,n)
 * The text is one buffer with '\n' line ends; columns are screen columns (tabs go to
 * the next multiple of 4, a UTF-8 character is one column). */

#include <stddef.h>
#include <stdint.h>

/* Key codes beyond ASCII. Shift with a cursor key selects, Ctrl jumps. */
#define TE_K_UP     0x11
#define TE_K_DOWN   0x12
#define TE_K_LEFT   0x13
#define TE_K_RIGHT  0x14
#define TE_K_HOME   0x1C
#define TE_K_END    0x1D
#define TE_K_PGUP   0x1E
#define TE_K_PGDN   0x1F
#define TE_K_SHIFT  0x88  /* + 0..7 in the order above */
#define TE_K_CTRL   0x90  /* + 0..7 in the order above */

#define TE_TAB        4
#define TE_UNDO_BYTES (2u * 1024u * 1024u)

enum { TE_OTHER = 0, TE_TYPE, TE_BACK };

typedef struct {
    int   pos, dlen, ilen;      /* at pos, dlen bytes were replaced by ilen bytes */
    int   cur0, anc0, cur1;     /* cursor and selection before, cursor after */
    int   kind;
    char *t;                    /* the deleted bytes, then the inserted ones */
} TeOp;

typedef struct {
    char *b;                    /* text, always ends with '\0' */
    int   n, cap, max;
    int   cur, anc;             /* cursor; anc != cur: selection between both */
    int   want;                 /* column to keep when moving up and down, -1 = none */
    int   top, left;            /* first visible line and column */
    int   rows, cols;           /* visible size, set by the drawing code */
    TeOp *op;
    int   ops, opcap, at;       /* ops [0..at) can be undone, [at..ops) redone */
    size_t op_bytes;
    int   merge;                /* the next typed character may join the last op */
    int   saved_at;             /* value of at when the text was saved, -1 = lost */
    int   crlf;                 /* the file had Windows line ends */
    int   full;                 /* the last insert did not fit */
    int   indent;               /* Enter keeps the indentation */
    int   drag;                 /* mouse button is held: 1 characters, 2 words */
    int   drag_a, drag_b;       /* word the drag began with */
    int   click_pos;
    uint64_t click_ms;
} TextEd;

static inline int te_cont(char c) { return ((uint8_t)c & 0xC0) == 0x80; }
static inline int te_next(const TextEd *t, int p) { if (p < t->n) ++p; while (p < t->n && te_cont(t->b[p])) ++p; return p; }
static inline int te_prev(const TextEd *t, int p) { if (p > 0) --p; while (p > 0 && te_cont(t->b[p])) --p; return p; }
static inline int te_sel_a(const TextEd *t) { return t->cur < t->anc ? t->cur : t->anc; }
static inline int te_sel_b(const TextEd *t) { return t->cur < t->anc ? t->anc : t->cur; }
static inline int te_has_sel(const TextEd *t) { return t->cur != t->anc; }
static inline int te_dirty(const TextEd *t) { return t->at != t->saved_at; }

static inline int te_line_start(const TextEd *t, int p) { while (p > 0 && t->b[p - 1] != '\n') --p; return p; }
static inline int te_line_end(const TextEd *t, int p) { while (p < t->n && t->b[p] != '\n') ++p; return p; }

static inline int te_line_of(const TextEd *t, int p)
{
    int l = 0;
    for (int i = 0; i < p; ++i) l += t->b[i] == '\n';
    return l;
}

static inline int te_lines(const TextEd *t) { return te_line_of(t, t->n) + 1; }

/* Start of a line; past the last one: start of the last one */
static inline int te_line_pos(const TextEd *t, int line)
{
    int p = 0;
    while (line > 0) {
        int e = te_line_end(t, p);
        if (e >= t->n) break;
        p = e + 1;
        --line;
    }
    return p;
}

static inline int te_col_of(const TextEd *t, int p)
{
    int c = 0;
    for (int i = te_line_start(t, p); i < p; i = te_next(t, i))
        c = t->b[i] == '\t' ? (c / TE_TAB + 1) * TE_TAB : c + 1;
    return c;
}

/* Position for a screen column in the line that starts at p */
static inline int te_at_col(const TextEd *t, int p, int col)
{
    int c = 0;
    while (p < t->n && t->b[p] != '\n') {
        int nc = t->b[p] == '\t' ? (c / TE_TAB + 1) * TE_TAB : c + 1;
        if (nc > col) {
            if (t->b[p] == '\t' && col - c > nc - col) p = te_next(t, p);
            break;
        }
        c = nc;
        p = te_next(t, p);
    }
    return p;
}

static inline void te_drop_ops(TextEd *t, int from, int to)
{
    for (int i = from; i < to; ++i) {
        t->op_bytes -= (size_t)(t->op[i].dlen + t->op[i].ilen);
        TE_FREE(t->op[i].t);
    }
    for (int i = to; i < t->ops; ++i) t->op[from + i - to] = t->op[i];
    t->ops -= to - from;
}

static inline int te_reserve(TextEd *t, int need)
{
    if (need < t->cap) return 1;
    int nc = need + need / 2 + 256;
    char *nb = (char *)TE_ALLOC((size_t)nc);
    if (!nb) return 0;
    if (t->b) { TE_MOVE(nb, t->b, (size_t)t->n); TE_FREE(t->b); }
    nb[t->n] = '\0';
    t->b = nb;
    t->cap = nc;
    return 1;
}

static inline void te_splice(TextEd *t, int pos, int dlen, const char *ins, int ilen)
{
    TE_MOVE(t->b + pos + ilen, t->b + pos + dlen, (size_t)(t->n - pos - dlen));
    if (ilen) TE_MOVE(t->b + pos, ins, (size_t)ilen);
    t->n += ilen - dlen;
    t->b[t->n] = '\0';
}

/* The only way text changes. Returns 0 if it does not fit; then nothing changed. */
static inline int te_replace(TextEd *t, int pos, int dlen, const char *ins, int ilen, int kind)
{
    t->full = 0;
    if (dlen == 0 && ilen == 0) return 1;
    if (ilen > t->max - (t->n - dlen) || !te_reserve(t, t->n - dlen + ilen)) { t->full = 1; return 0; }

    /* Join with the last step? Typing is undone word by word, not letter by letter. */
    TeOp *l = t->at > 0 && t->at == t->ops ? &t->op[t->at - 1] : 0;
    int join = l && t->merge && kind != TE_OTHER && l->kind == kind && t->saved_at != t->at && l->dlen + l->ilen < 256;
    if (join && kind == TE_TYPE)
        join = dlen == 0 && pos == l->pos + l->ilen && ins[0] != '\n' && l->t[l->dlen + l->ilen - 1] != '\n' &&
               !(l->t[l->dlen + l->ilen - 1] == ' ' && ins[0] != ' ');
    else if (join)
        join = ilen == 0 && l->ilen == 0 && (pos + dlen == l->pos || pos == l->pos);

    int od = join ? l->dlen : 0, oi = join ? l->ilen : 0;
    char *m = (char *)TE_ALLOC((size_t)(od + oi + dlen + ilen) + 1);
    if (!m) { t->full = 1; return 0; }
    if (join && kind == TE_BACK) {
        int before = pos + dlen == l->pos; /* Backspace puts in front, Delete behind */
        TE_MOVE(m + (before ? dlen : 0), l->t, (size_t)od);
        TE_MOVE(m + (before ? 0 : od), t->b + pos, (size_t)dlen);
    } else {
        if (join) TE_MOVE(m, l->t, (size_t)(od + oi));
        TE_MOVE(m + od + oi, t->b + pos, (size_t)dlen);
        if (ilen) TE_MOVE(m + od + oi + dlen, ins, (size_t)ilen);
    }

    if (join) {
        TE_FREE(l->t);
        l->t = m;
        l->dlen += dlen;
        l->ilen += ilen;
        if (kind == TE_BACK) l->pos = pos;
        l->cur1 = pos + ilen;
    } else {
        if (t->saved_at > t->at) t->saved_at = -1;
        te_drop_ops(t, t->at, t->ops);
        if (t->ops == t->opcap) {
            int nc = t->opcap ? t->opcap * 2 : 64;
            TeOp *no = (TeOp *)TE_ALLOC((size_t)nc * sizeof(TeOp));
            if (!no) { TE_FREE(m); t->full = 1; return 0; }
            if (t->op) { TE_MOVE(no, t->op, (size_t)t->ops * sizeof(TeOp)); TE_FREE(t->op); }
            t->op = no;
            t->opcap = nc;
        }
        TeOp *o = &t->op[t->ops++];
        o->pos = pos; o->dlen = dlen; o->ilen = ilen;
        o->cur0 = t->cur; o->anc0 = t->anc; o->cur1 = pos + ilen;
        o->kind = kind; o->t = m;
        t->at = t->ops;
    }
    t->op_bytes += (size_t)(dlen + ilen);
    te_splice(t, pos, dlen, ins, ilen);
    t->cur = t->anc = pos + ilen;
    t->want = -1;
    t->merge = kind != TE_OTHER;

    int drop = 0;
    size_t left = t->op_bytes;
    while (left > TE_UNDO_BYTES && drop < t->ops - 1) { left -= (size_t)(t->op[drop].dlen + t->op[drop].ilen); ++drop; }
    if (drop) {
        te_drop_ops(t, 0, drop);
        t->at -= drop;
        t->saved_at = t->saved_at >= drop ? t->saved_at - drop : -1;
    }
    return 1;
}

static inline int te_undo(TextEd *t)
{
    if (t->at == 0) return 0;
    TeOp *o = &t->op[--t->at];
    if (!te_reserve(t, t->n + o->dlen)) { ++t->at; return 0; }
    te_splice(t, o->pos, o->ilen, o->t, o->dlen);
    t->cur = o->cur0;
    t->anc = o->anc0;
    t->want = -1;
    t->merge = 0;
    return 1;
}

static inline int te_redo(TextEd *t)
{
    if (t->at == t->ops) return 0;
    TeOp *o = &t->op[t->at];
    if (!te_reserve(t, t->n + o->ilen)) return 0;
    ++t->at;
    te_splice(t, o->pos, o->dlen, o->t + o->dlen, o->ilen);
    t->cur = t->anc = o->cur1;
    t->want = -1;
    t->merge = 0;
    return 1;
}

/* Copies text without '\r' and other control characters; returns the length */
static inline int te_clean(char *d, const char *s, int n, int *crlf)
{
    int m = 0;
    for (int i = 0; i < n; ++i) {
        uint8_t c = (uint8_t)s[i];
        if (c == '\r') { if (i + 1 < n && s[i + 1] == '\n') { if (crlf) *crlf = 1; continue; } c = '\n'; }
        if (c < 32 && c != '\n' && c != '\t') continue;
        if (c == 127) continue;
        d[m++] = (char)c;
    }
    return m;
}

/* New content, e.g. a file. Forgets the undo steps. Returns 0 if it is too long. */
static inline int te_set(TextEd *t, const char *s, int n)
{
    if (n > t->max || !te_reserve(t, n)) return 0;
    te_drop_ops(t, 0, t->ops);
    t->crlf = 0;
    t->n = te_clean(t->b, s, n, &t->crlf);
    t->b[t->n] = '\0';
    t->cur = t->anc = t->top = t->left = t->at = t->saved_at = t->merge = t->drag = 0;
    t->want = -1;
    return 1;
}

static inline void te_init(TextEd *t, int max)
{
    t->max = max;
    t->rows = t->cols = 1;
    (void)te_set(t, "", 0);
}

/* Puts text at the cursor, in place of the selection */
static inline int te_insert(TextEd *t, const char *s, int n)
{
    char *c = (char *)TE_ALLOC((size_t)n + 1);
    if (!c) { t->full = 1; return 0; }
    n = te_clean(c, s, n, 0);
    int ok = te_replace(t, te_sel_a(t), te_sel_b(t) - te_sel_a(t), c, n, TE_OTHER);
    TE_FREE(c);
    return ok;
}

/* The text as it goes into the file: with Windows line ends if it came with them.
 * *len_out receives the length; free with TE_FREE. */
static inline char *te_export(const TextEd *t, size_t *len_out)
{
    size_t n = (size_t)t->n;
    if (t->crlf) n += (size_t)te_line_of(t, t->n);
    char *o = (char *)TE_ALLOC(n + 1);
    if (!o) return 0;
    size_t m = 0;
    for (int i = 0; i < t->n; ++i) {
        if (t->crlf && t->b[i] == '\n') o[m++] = '\r';
        o[m++] = t->b[i];
    }
    o[m] = '\0';
    *len_out = m;
    return o;
}

static inline void te_mark_saved(TextEd *t) { t->saved_at = t->at; t->merge = 0; }

/* Scroll so that the cursor is visible */
static inline void te_show(TextEd *t)
{
    int l = te_line_of(t, t->cur), c = te_col_of(t, t->cur);
    if (l < t->top) t->top = l;
    if (l >= t->top + t->rows) t->top = l - t->rows + 1;
    if (c < t->left) t->left = c > 8 ? c - 8 : 0;
    if (c >= t->left + t->cols) t->left = c - t->cols + 1 + (t->cols > 16 ? 8 : 0);
}

static inline void te_scroll(TextEd *t, int lines)
{
    int last = te_lines(t) - 1;
    t->top += lines;
    if (t->top > last) t->top = last;
    if (t->top < 0) t->top = 0;
}

static inline int te_wordch(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || (uint8_t)c >= 0x80;
}

static inline void te_word_at(const TextEd *t, int p, int *a, int *b)
{
    int s = p, e = p;
    if (p < t->n && te_wordch(t->b[p])) {
        while (s > 0 && te_wordch(t->b[s - 1])) --s;
        while (e < t->n && te_wordch(t->b[e])) ++e;
    } else if (p < t->n && t->b[p] != '\n') {
        e = te_next(t, p);
    } else {
        while (s > 0 && te_wordch(t->b[s - 1])) --s;
    }
    *a = s;
    *b = e;
}

static inline void te_goto(TextEd *t, int p, int select)
{
    t->cur = p;
    if (!select) t->anc = p;
    t->merge = 0;
}

static inline void te_move(TextEd *t, int key, int sel, int word)
{
    int p = t->cur, want = -1;
    if (key == TE_K_LEFT || key == TE_K_RIGHT) {
        int right = key == TE_K_RIGHT;
        if (!sel && !word && te_has_sel(t)) p = right ? te_sel_b(t) : te_sel_a(t);
        else if (!word) p = right ? te_next(t, p) : te_prev(t, p);
        else if (right) {
            while (p < t->n && te_wordch(t->b[p])) ++p;
            while (p < t->n && !te_wordch(t->b[p])) ++p;
        } else {
            while (p > 0 && !te_wordch(t->b[p - 1])) --p;
            while (p > 0 && te_wordch(t->b[p - 1])) --p;
        }
    } else if (key == TE_K_HOME) {
        int s = te_line_start(t, p), f = s;
        while (t->b[f] == ' ' || t->b[f] == '\t') ++f;
        p = word ? 0 : p == f ? s : f; /* first to the text, then to the margin */
    } else if (key == TE_K_END) {
        p = word ? t->n : te_line_end(t, p);
    } else {
        int step = key == TE_K_UP || key == TE_K_DOWN ? 1 : t->rows > 2 ? t->rows - 1 : 1;
        int down = key == TE_K_DOWN || key == TE_K_PGDN;
        want = t->want >= 0 ? t->want : te_col_of(t, p);
        int l = te_line_of(t, p) + (down ? step : -step), last = te_lines(t) - 1;
        if (l < 0) p = 0;
        else if (l > last) p = t->n;
        else p = te_at_col(t, te_line_pos(t, l), want);
        if (step > 1) te_scroll(t, down ? step : -step);
    }
    te_goto(t, p, sel);
    t->want = want;
}

/* Editing and cursor keys; returns 1 if the key was used. Copying is up to the caller. */
static inline int te_key(TextEd *t, uint32_t k)
{
    static const uint8_t order[8] = { TE_K_UP, TE_K_DOWN, TE_K_LEFT, TE_K_RIGHT, TE_K_HOME, TE_K_END, TE_K_PGUP, TE_K_PGDN };
    int a = te_sel_a(t), b = te_sel_b(t);
    if (k >= TE_K_SHIFT && k < TE_K_SHIFT + 8)    te_move(t, order[k - TE_K_SHIFT], 1, 0);
    else if (k >= TE_K_CTRL && k < TE_K_CTRL + 8) te_move(t, order[k - TE_K_CTRL], 0, 1);
    else if ((k >= TE_K_UP && k <= TE_K_RIGHT) || (k >= TE_K_HOME && k <= TE_K_PGDN)) te_move(t, (int)k, 0, 0);
    else if (k == 1)  { t->anc = 0; t->cur = t->n; t->merge = 0; return 1; } /* Ctrl+A, view stays */
    else if (k == 26) (void)te_undo(t);
    else if (k == 25) (void)te_redo(t);
    else if (k == '\b' || k == 127) {
        if (a == b) {
            if (k == '\b') a = te_prev(t, a); else b = te_next(t, b);
            (void)te_replace(t, a, b - a, 0, 0, TE_BACK);
        } else {
            (void)te_replace(t, a, b - a, 0, 0, TE_OTHER);
        }
    } else if (k == '\n') {
        char in[66];
        int m = 0;
        in[m++] = '\n';
        if (t->indent)
            for (int i = te_line_start(t, a); i < a && m < 65 && (t->b[i] == ' ' || t->b[i] == '\t'); ++i) in[m++] = t->b[i];
        (void)te_replace(t, a, b - a, in, m, TE_OTHER);
    } else if (k == '\t') {
        (void)te_replace(t, a, b - a, "    ", TE_TAB - te_col_of(t, a) % TE_TAB, TE_OTHER);
    } else if (k >= 32 && k < 127) {
        char c = (char)k;
        (void)te_replace(t, a, b - a, &c, 1, TE_TYPE);
    } else if (k >= 0xA0 && k <= 0xFF) { /* the keyboard sends Latin-1 */
        char c[2] = { (char)(0xC0 | (k >> 6)), (char)(0x80 | (k & 63)) };
        (void)te_replace(t, a, b - a, c, 2, TE_TYPE);
    } else {
        return 0;
    }
    te_show(t);
    return 1;
}

/* Mouse, in rows and columns of the visible area (may lie outside while dragging) */
static inline int te_hit(TextEd *t, int row, int col)
{
    int l = t->top + row;
    if (l < 0) return 0;
    if (l >= te_lines(t)) return t->n;
    return te_at_col(t, te_line_pos(t, l), t->left + col < 0 ? 0 : t->left + col);
}

static inline void te_mouse_down(TextEd *t, int row, int col, uint64_t now_ms)
{
    int p = te_hit(t, row, col);
    if (p == t->click_pos && t->click_ms && now_ms - t->click_ms < 450) { /* double click: the word */
        te_word_at(t, p, &t->drag_a, &t->drag_b);
        t->anc = t->drag_a;
        t->cur = t->drag_b;
        t->merge = 0;
        t->drag = 2;
        t->click_ms = 0;
    } else {
        te_goto(t, p, 0);
        t->drag = 1;
        t->click_ms = now_ms ? now_ms : 1;
    }
    t->click_pos = p;
    t->want = -1;
}

static inline void te_mouse_drag(TextEd *t, int row, int col)
{
    if (!t->drag) return;
    int p = te_hit(t, row, col);
    if (t->drag == 2) {
        int a, b;
        te_word_at(t, p, &a, &b);
        if (p < t->drag_a) { t->anc = t->drag_b; t->cur = a; }
        else               { t->anc = t->drag_a; t->cur = b > t->drag_b ? b : t->drag_b; }
    } else {
        t->cur = p;
    }
    t->merge = 0;
    if (row < 0 || row >= t->rows || col < 0 || col >= t->cols) te_show(t);
}

static inline void te_mouse_up(TextEd *t) { t->drag = 0; }

/* One visible line as text for the 8x8 fonts: Latin-1, tabs as blanks.
 * *sa and *sb receive the selected columns (sa == sb: none). Returns the length. */
static inline int te_view(const TextEd *t, int start, char *out, int cap, int *sa, int *sb)
{
    int a = te_sel_a(t), b = te_sel_b(t), col = 0, n = 0;
    int c0 = -1, c1 = -1, p = start;
    int limit = t->cols < cap - 1 ? t->cols : cap - 1;
    for (;;) {
        if (p == a) c0 = col;
        if (p == b) c1 = col;
        if (p >= t->n || t->b[p] == '\n') break;
        uint8_t c = (uint8_t)t->b[p];
        int w = c == '\t' ? (col / TE_TAB + 1) * TE_TAB - col : 1;
        if (c == '\t') c = ' ';
        else if (c == 0xC2 || c == 0xC3) c = p + 1 < t->n && te_cont(t->b[p + 1]) ? (uint8_t)((c << 6) | ((uint8_t)t->b[p + 1] & 63)) : '?';
        else if (c >= 0x80) c = '?';
        for (int i = 0; i < w; ++i, ++col)
            if (col >= t->left && n < limit) out[n++] = (char)c;
        p = te_next(t, p);
    }
    out[n] = '\0';
    if (a < start) c0 = 0;
    if (b > p) c1 = col + 1; /* the line end is selected, too */
    if (a == b || a > p || b < start) { *sa = *sb = 0; return n; }
    c0 -= t->left; c1 -= t->left;
    *sa = c0 < 0 ? 0 : c0 > limit ? limit : c0;
    *sb = c1 < 0 ? 0 : c1 > limit ? limit : c1;
    return n;
}

#endif
