#include "libc.h"

/* =========================================================================
 * AI-OS Python 3 Interpreter (Ring-3 ELF64)
 * Supports: int, float, bool, None, str (+ f-strings), list (+ comprehensions),
 *           tuple, dict, def/lambda/closures, class/objects, if/elif/else,
 *           while, for..in, try/except, import (math, time, os, random, gfx, net),
 *           file I/O open(), interactive REPL & script execution.
 * ========================================================================= */

typedef enum {
    PY_NONE = 0, PY_BOOL, PY_INT, PY_FLOAT, PY_STR,
    PY_LIST, PY_TUPLE, PY_DICT, PY_FUNC, PY_CFUNC,
    PY_CLASS, PY_INST, PY_MODULE, PY_FILE
} PyType;

typedef struct PyVal PyVal;
typedef struct PyEnv PyEnv;
typedef struct AstNode AstNode;

typedef PyVal *(*PyCFunc)(int argc, PyVal **argv);

typedef struct {
    char  *key;
    PyVal *val;
} PyDictEnt;

struct PyVal {
    int    ref;
    PyType type;
    union {
        int64_t ival;
        double  fval;
        struct { char *s; size_t len; } str;
        struct { PyVal **items; size_t len; size_t cap; } seq;
        struct { PyDictEnt *ents; size_t len; size_t cap; } dict;
        struct {
            char    *name;
            char   **params;
            AstNode **defaults;
            int      nparams;
            AstNode *body;
            PyEnv   *closure;
            int      is_lambda;
        } fn;
        struct { const char *name; PyCFunc fn; } cfn;
        struct { char *name; PyVal *attrs; } cls;
        struct { PyVal *cls; PyVal *attrs; } inst;
        struct { const char *name; PyVal *attrs; } mod;
        struct { int fd; int closed; } file;
    } u;
};

struct PyEnv {
    int      ref;
    PyVal   *vars;   /* PY_DICT */
    PyEnv   *parent;
};

typedef enum {
    SIG_NONE = 0, SIG_RETURN, SIG_BREAK, SIG_CONTINUE, SIG_ERR
} ExecSig;

static ExecSig g_sig = SIG_NONE;
static PyVal  *g_sig_val = 0;
static char    g_err_msg[256];
static PyVal  *g_none = 0;
static PyVal  *g_true = 0;
static PyVal  *g_false = 0;
static PyEnv  *g_globals = 0;

/* --- Value Constructors & Refcounting --- */
static PyVal *py_alloc(PyType t)
{
    PyVal *v = (PyVal *)calloc(1, sizeof(PyVal));
    if (!v) return 0;
    v->ref = 1;
    v->type = t;
    return v;
}

static PyVal *py_inc(PyVal *v)
{
    if (v && v != g_none && v != g_true && v != g_false)
        v->ref++;
    return v;
}

static void py_dec(PyVal *v);

static PyEnv *env_new(PyEnv *parent);
static void   env_dec(PyEnv *e);

static void py_dec(PyVal *v)
{
    if (!v || v == g_none || v == g_true || v == g_false)
        return;
    if (--v->ref > 0)
        return;
    switch (v->type) {
    case PY_STR:
        free(v->u.str.s);
        break;
    case PY_LIST:
    case PY_TUPLE:
        for (size_t i = 0; i < v->u.seq.len; ++i) py_dec(v->u.seq.items[i]);
        free(v->u.seq.items);
        break;
    case PY_DICT:
        for (size_t i = 0; i < v->u.dict.len; ++i) {
            free(v->u.dict.ents[i].key);
            py_dec(v->u.dict.ents[i].val);
        }
        free(v->u.dict.ents);
        break;
    case PY_FUNC:
        if (v->u.fn.closure) env_dec(v->u.fn.closure);
        break;
    case PY_CLASS:
        free(v->u.cls.name);
        py_dec(v->u.cls.attrs);
        break;
    case PY_INST:
        py_dec(v->u.inst.cls);
        py_dec(v->u.inst.attrs);
        break;
    case PY_MODULE:
        py_dec(v->u.mod.attrs);
        break;
    case PY_FILE:
        if (!v->u.file.closed && v->u.file.fd >= 3) sys_close(v->u.file.fd);
        break;
    default:
        break;
    }
    free(v);
}

static PyEnv *env_new(PyEnv *parent)
{
    PyEnv *e = (PyEnv *)calloc(1, sizeof(PyEnv));
    e->ref = 1;
    e->vars = py_alloc(PY_DICT);
    e->parent = parent;
    if (parent) parent->ref++;
    return e;
}

static void env_dec(PyEnv *e)
{
    if (!e || --e->ref > 0) return;
    py_dec(e->vars);
    if (e->parent) env_dec(e->parent);
    free(e);
}

static PyVal *py_int(int64_t x)   { PyVal *v = py_alloc(PY_INT); v->u.ival = x; return v; }
static PyVal *py_float(double x)  { PyVal *v = py_alloc(PY_FLOAT); v->u.fval = x; return v; }
static PyVal *py_bool(int b)      { return b ? g_true : g_false; }
static PyVal *py_str_n(const char *s, size_t n)
{
    PyVal *v = py_alloc(PY_STR);
    v->u.str.s = (char *)malloc(n + 1);
    if (n > 0 && s) memcpy(v->u.str.s, s, n);
    v->u.str.s[n] = '\0';
    v->u.str.len = n;
    return v;
}
static PyVal *py_str(const char *s) { return py_str_n(s ? s : "", s ? strlen(s) : 0); }
static PyVal *py_list(void)         { return py_alloc(PY_LIST); }
static PyVal *py_tuple(void)        { return py_alloc(PY_TUPLE); }
static PyVal *py_dict(void)         { return py_alloc(PY_DICT); }

static void seq_push(PyVal *seq, PyVal *item)
{
    if (seq->u.seq.len >= seq->u.seq.cap) {
        size_t nc = seq->u.seq.cap ? seq->u.seq.cap * 2 : 8;
        seq->u.seq.items = (PyVal **)realloc(seq->u.seq.items, nc * sizeof(PyVal *));
        seq->u.seq.cap = nc;
    }
    seq->u.seq.items[seq->u.seq.len++] = py_inc(item);
}

static void dict_set(PyVal *d, const char *key, PyVal *val)
{
    for (size_t i = 0; i < d->u.dict.len; ++i) {
        if (strcmp(d->u.dict.ents[i].key, key) == 0) {
            py_dec(d->u.dict.ents[i].val);
            d->u.dict.ents[i].val = py_inc(val);
            return;
        }
    }
    if (d->u.dict.len >= d->u.dict.cap) {
        size_t nc = d->u.dict.cap ? d->u.dict.cap * 2 : 8;
        d->u.dict.ents = (PyDictEnt *)realloc(d->u.dict.ents, nc * sizeof(PyDictEnt));
        d->u.dict.cap = nc;
    }
    d->u.dict.ents[d->u.dict.len].key = strdup(key);
    d->u.dict.ents[d->u.dict.len].val = py_inc(val);
    d->u.dict.len++;
}

static PyVal *dict_get(PyVal *d, const char *key)
{
    for (size_t i = 0; i < d->u.dict.len; ++i) {
        if (strcmp(d->u.dict.ents[i].key, key) == 0)
            return d->u.dict.ents[i].val;
    }
    return 0;
}

static int dict_del(PyVal *d, const char *key)
{
    for (size_t i = 0; i < d->u.dict.len; ++i) {
        if (strcmp(d->u.dict.ents[i].key, key) == 0) {
            free(d->u.dict.ents[i].key);
            py_dec(d->u.dict.ents[i].val);
            for (size_t j = i; j + 1 < d->u.dict.len; ++j)
                d->u.dict.ents[j] = d->u.dict.ents[j + 1];
            d->u.dict.len--;
            return 1;
        }
    }
    return 0;
}

static PyVal *py_err(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_err_msg, sizeof(g_err_msg), fmt, ap);
    va_end(ap);
    g_sig = SIG_ERR;
    return 0;
}

static int py_truthy(PyVal *v)
{
    if (!v || v == g_none || v == g_false) return 0;
    if (v == g_true) return 1;
    switch (v->type) {
    case PY_INT:   return v->u.ival != 0;
    case PY_FLOAT: return v->u.fval != 0.0;
    case PY_STR:   return v->u.str.len > 0;
    case PY_LIST:
    case PY_TUPLE: return v->u.seq.len > 0;
    case PY_DICT:  return v->u.dict.len > 0;
    default:       return 1;
    }
}

static int is_num(PyVal *v) { return v && (v->type == PY_INT || v->type == PY_BOOL || v->type == PY_FLOAT); }
static double as_double(PyVal *v)
{
    if (v->type == PY_FLOAT) return v->u.fval;
    if (v->type == PY_BOOL)  return (v == g_true) ? 1.0 : 0.0;
    return (double)v->u.ival;
}
static int64_t as_int(PyVal *v)
{
    if (v->type == PY_BOOL) return (v == g_true) ? 1 : 0;
    if (v->type == PY_FLOAT) return (int64_t)v->u.fval;
    return v->u.ival;
}

static void py_to_str_buf(PyVal *v, char *out, size_t cap, int repr)
{
    if (!v || v == g_none) { strncpy(out, "None", cap); return; }
    if (v == g_true)  { strncpy(out, "True", cap); return; }
    if (v == g_false) { strncpy(out, "False", cap); return; }
    switch (v->type) {
    case PY_INT:   snprintf(out, cap, "%ld", (long)v->u.ival); break;
    case PY_FLOAT: snprintf(out, cap, "%g", v->u.fval); break;
    case PY_STR:
        if (repr) snprintf(out, cap, "'%s'", v->u.str.s);
        else      strncpy(out, v->u.str.s, cap);
        break;
    case PY_LIST:
    case PY_TUPLE: {
        size_t pos = 0;
        out[pos++] = (v->type == PY_LIST) ? '[' : '(';
        for (size_t i = 0; i < v->u.seq.len && pos + 8 < cap; ++i) {
            if (i > 0) { out[pos++] = ','; out[pos++] = ' '; }
            char sub[192];
            py_to_str_buf(v->u.seq.items[i], sub, sizeof(sub), 1);
            size_t sl = strlen(sub);
            if (pos + sl + 4 >= cap) { strcpy(out + pos, "..."); pos += 3; break; }
            memcpy(out + pos, sub, sl); pos += sl;
        }
        if (v->type == PY_TUPLE && v->u.seq.len == 1 && pos + 2 < cap) out[pos++] = ',';
        out[pos++] = (v->type == PY_LIST) ? ']' : ')';
        out[pos] = '\0';
        break;
    }
    case PY_DICT: {
        size_t pos = 0;
        out[pos++] = '{';
        for (size_t i = 0; i < v->u.dict.len && pos + 12 < cap; ++i) {
            if (i > 0) { out[pos++] = ','; out[pos++] = ' '; }
            char sub[160];
            py_to_str_buf(v->u.dict.ents[i].val, sub, sizeof(sub), 1);
            int w = snprintf(out + pos, cap - pos, "'%s': %s", v->u.dict.ents[i].key, sub);
            if (w > 0) pos += (size_t)w;
        }
        if (pos + 2 < cap) out[pos++] = '}';
        out[pos] = '\0';
        break;
    }
    case PY_FUNC:   snprintf(out, cap, "<function %s>", v->u.fn.name ? v->u.fn.name : "lambda"); break;
    case PY_CFUNC:  snprintf(out, cap, "<built-in %s>", v->u.cfn.name); break;
    case PY_CLASS:  snprintf(out, cap, "<class '%s'>", v->u.cls.name); break;
    case PY_INST:   snprintf(out, cap, "<%s object>", v->u.inst.cls->u.cls.name); break;
    case PY_MODULE: snprintf(out, cap, "<module '%s'>", v->u.mod.name); break;
    case PY_FILE:   snprintf(out, cap, "<file fd=%d>", v->u.file.fd); break;
    default:        strncpy(out, "<object>", cap); break;
    }
    out[cap - 1] = '\0';
}

static PyVal *py_to_str(PyVal *v)
{
    if (v && v->type == PY_STR) return py_inc(v);
    char buf[1024];
    py_to_str_buf(v, buf, sizeof(buf), 0);
    return py_str(buf);
}

static int py_eq(PyVal *a, PyVal *b)
{
    if (a == b) return 1;
    if (!a || !b) return 0;
    if (is_num(a) && is_num(b)) {
        if (a->type == PY_FLOAT || b->type == PY_FLOAT)
            return as_double(a) == as_double(b);
        return as_int(a) == as_int(b);
    }
    if (a->type != b->type) return 0;
    if (a->type == PY_STR) return strcmp(a->u.str.s, b->u.str.s) == 0;
    if (a->type == PY_LIST || a->type == PY_TUPLE) {
        if (a->u.seq.len != b->u.seq.len) return 0;
        for (size_t i = 0; i < a->u.seq.len; ++i)
            if (!py_eq(a->u.seq.items[i], b->u.seq.items[i])) return 0;
        return 1;
    }
    return 0;
}

static int py_cmp(PyVal *a, PyVal *b, int *err)
{
    if (is_num(a) && is_num(b)) {
        if (a->type == PY_FLOAT || b->type == PY_FLOAT) {
            double da = as_double(a), db = as_double(b);
            return (da < db) ? -1 : (da > db ? 1 : 0);
        }
        int64_t ia = as_int(a), ib = as_int(b);
        return (ia < ib) ? -1 : (ia > ib ? 1 : 0);
    }
    if (a->type == PY_STR && b->type == PY_STR) {
        int c = strcmp(a->u.str.s, b->u.str.s);
        return (c < 0) ? -1 : (c > 0 ? 1 : 0);
    }
    *err = 1;
    return 0;
}

/* --- Lexer with INDENT / DEDENT --- */
typedef enum {
    TK_EOF = 0, TK_NEWLINE, TK_INDENT, TK_DEDENT,
    TK_INT, TK_FLOAT, TK_STR, TK_FSTR, TK_ID,
    TK_DEF, TK_CLASS, TK_IF, TK_ELIF, TK_ELSE, TK_WHILE, TK_FOR, TK_IN,
    TK_NOT, TK_AND, TK_OR, TK_IS, TK_RETURN, TK_BREAK, TK_CONT, TK_PASS,
    TK_IMPORT, TK_FROM, TK_AS, TK_LAMBDA, TK_TRUE, TK_FALSE, TK_NONE,
    TK_TRY, TK_EXCEPT, TK_RAISE, TK_GLOBAL, TK_DEL,
    TK_EQ, TK_NE, TK_LE, TK_GE, TK_FLOORDIV, TK_POW, TK_SHL, TK_SHR,
    TK_PLUSEQ, TK_MINUSEQ, TK_MULEQ, TK_DIVEQ,
    TK_PLUS, TK_MINUS, TK_STAR, TK_SLASH, TK_MOD, TK_AMP, TK_PIPE, TK_CARET, TK_TILDE,
    TK_ASSIGN, TK_LT, TK_GT, TK_LPAREN, TK_RPAREN, TK_LBRACK, TK_RBRACK,
    TK_LBRACE, TK_RBRACE, TK_COMMA, TK_COLON, TK_DOT
} TokKind;

typedef struct {
    TokKind kind;
    int64_t ival;
    double  fval;
    char   *text;
    int     line;
} Token;

typedef struct {
    Token *toks;
    int    len;
    int    cap;
    int    pos;
} Lexer;

static void lex_push(Lexer *lx, TokKind k, int line, const char *txt, int64_t iv, double fv)
{
    if (lx->len >= lx->cap) {
        lx->cap = lx->cap ? lx->cap * 2 : 128;
        lx->toks = (Token *)realloc(lx->toks, (size_t)lx->cap * sizeof(Token));
    }
    Token *t = &lx->toks[lx->len++];
    t->kind = k; t->line = line; t->ival = iv; t->fval = fv;
    t->text = txt ? strdup(txt) : 0;
}

static TokKind kw_lookup(const char *s)
{
    struct { const char *w; TokKind k; } kw[] = {
        {"def", TK_DEF}, {"class", TK_CLASS}, {"if", TK_IF}, {"elif", TK_ELIF},
        {"else", TK_ELSE}, {"while", TK_WHILE}, {"for", TK_FOR}, {"in", TK_IN},
        {"not", TK_NOT}, {"and", TK_AND}, {"or", TK_OR}, {"is", TK_IS},
        {"return", TK_RETURN}, {"break", TK_BREAK}, {"continue", TK_CONT}, {"pass", TK_PASS},
        {"import", TK_IMPORT}, {"from", TK_FROM}, {"as", TK_AS}, {"lambda", TK_LAMBDA},
        {"True", TK_TRUE}, {"False", TK_FALSE}, {"None", TK_NONE},
        {"try", TK_TRY}, {"except", TK_EXCEPT}, {"raise", TK_RAISE},
        {"global", TK_GLOBAL}, {"del", TK_DEL}
    };
    for (size_t i = 0; i < sizeof(kw) / sizeof(kw[0]); ++i)
        if (strcmp(s, kw[i].w) == 0) return kw[i].k;
    return TK_ID;
}

static int lex_tokenize(Lexer *lx, const char *src)
{
    memset(lx, 0, sizeof(*lx));
    int indent_stk[64];
    int indent_top = 0;
    indent_stk[0] = 0;
    int paren = 0;
    int line = 1;
    int at_bol = 1;
    const char *p = src;

    while (*p) {
        if (at_bol && paren == 0) {
            int col = 0;
            while (*p == ' ' || *p == '\t') {
                col += (*p == '\t') ? 4 : 1;
                ++p;
            }
            if (*p == '\r') ++p;
            if (*p == '\n' || *p == '#') {
                while (*p && *p != '\n') ++p;
                if (*p == '\n') { ++p; ++line; }
                continue;
            }
            if (!*p) break;
            if (col > indent_stk[indent_top]) {
                if (indent_top + 1 < 64) indent_stk[++indent_top] = col;
                lex_push(lx, TK_INDENT, line, 0, 0, 0);
            } else {
                while (col < indent_stk[indent_top] && indent_top > 0) {
                    --indent_top;
                    lex_push(lx, TK_DEDENT, line, 0, 0, 0);
                }
                if (col != indent_stk[indent_top]) {
                    py_err("IndentationError at line %d", line);
                    return -1;
                }
            }
            at_bol = 0;
        }

        while (*p == ' ' || *p == '\t' || *p == '\r') ++p;
        if (*p == '#') { while (*p && *p != '\n') ++p; }
        if (*p == '\0') break;
        if (*p == '\n') {
            if (paren == 0 && lx->len > 0 && lx->toks[lx->len - 1].kind != TK_NEWLINE &&
                lx->toks[lx->len - 1].kind != TK_INDENT && lx->toks[lx->len - 1].kind != TK_DEDENT) {
                lex_push(lx, TK_NEWLINE, line, 0, 0, 0);
            }
            ++p; ++line;
            if (paren == 0) at_bol = 1;
            continue;
        }
        if (*p == '\\' && (p[1] == '\n' || (p[1] == '\r' && p[2] == '\n'))) {
            ++p; if (*p == '\r') ++p; if (*p == '\n') { ++p; ++line; }
            continue;
        }

        /* f-string or regular string */
        int is_fstr = 0;
        if ((*p == 'f' || *p == 'F') && (p[1] == '"' || p[1] == '\'')) {
            is_fstr = 1; ++p;
        }
        if (*p == '"' || *p == '\'') {
            char q = *p++;
            int triple = (p[0] == q && p[1] == q);
            if (triple) p += 2;
            size_t cap = 64, n = 0;
            char *buf = (char *)malloc(cap);
            while (*p) {
                if (triple) {
                    if (p[0] == q && p[1] == q && p[2] == q) { p += 3; break; }
                } else {
                    if (*p == q) { ++p; break; }
                    if (*p == '\n') break;
                }
                char ch = *p++;
                if (ch == '\\' && *p) {
                    char esc = *p++;
                    if (esc == 'n') ch = '\n';
                    else if (esc == 't') ch = '\t';
                    else if (esc == 'r') ch = '\r';
                    else if (esc == '0') ch = '\0';
                    else ch = esc;
                } else if (ch == '\n') ++line;
                if (n + 2 >= cap) { cap *= 2; buf = (char *)realloc(buf, cap); }
                buf[n++] = ch;
            }
            buf[n] = '\0';
            lex_push(lx, is_fstr ? TK_FSTR : TK_STR, line, buf, 0, 0);
            free(buf);
            continue;
        }

        /* Numbers */
        if ((*p >= '0' && *p <= '9') || (*p == '.' && p[1] >= '0' && p[1] <= '9')) {
            const char *st = p;
            int is_fl = 0;
            if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X' || p[1] == 'b' || p[1] == 'B')) {
                char *ep = 0;
                int64_t iv = strtoll_simple(p, &ep, 0);
                p = ep;
                lex_push(lx, TK_INT, line, 0, iv, 0);
            } else {
                while (*p >= '0' && *p <= '9') ++p;
                if (*p == '.' && p[1] != '.') {
                    is_fl = 1; ++p;
                    while (*p >= '0' && *p <= '9') ++p;
                }
                if (*p == 'e' || *p == 'E') {
                    is_fl = 1; ++p;
                    if (*p == '+' || *p == '-') ++p;
                    while (*p >= '0' && *p <= '9') ++p;
                }
                if (is_fl) {
                    double fv = strtod_simple(st, 0);
                    lex_push(lx, TK_FLOAT, line, 0, 0, fv);
                } else {
                    int64_t iv = strtoll_simple(st, 0, 10);
                    lex_push(lx, TK_INT, line, 0, iv, 0);
                }
            }
            continue;
        }

        /* Identifiers / Keywords */
        if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || *p == '_') {
            char id[128]; size_t k = 0;
            while (((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
                    (*p >= '0' && *p <= '9') || *p == '_') && k + 1 < sizeof(id)) {
                id[k++] = *p++;
            }
            id[k] = '\0';
            lex_push(lx, kw_lookup(id), line, id, 0, 0);
            continue;
        }

        /* Multi-char operators */
        if (p[0] == '*' && p[1] == '*') { lex_push(lx, TK_POW, line, 0, 0, 0); p += 2; continue; }
        if (p[0] == '/' && p[1] == '/') { lex_push(lx, TK_FLOORDIV, line, 0, 0, 0); p += 2; continue; }
        if (p[0] == '=' && p[1] == '=') { lex_push(lx, TK_EQ, line, 0, 0, 0); p += 2; continue; }
        if (p[0] == '!' && p[1] == '=') { lex_push(lx, TK_NE, line, 0, 0, 0); p += 2; continue; }
        if (p[0] == '<' && p[1] == '=') { lex_push(lx, TK_LE, line, 0, 0, 0); p += 2; continue; }
        if (p[0] == '>' && p[1] == '=') { lex_push(lx, TK_GE, line, 0, 0, 0); p += 2; continue; }
        if (p[0] == '<' && p[1] == '<') { lex_push(lx, TK_SHL, line, 0, 0, 0); p += 2; continue; }
        if (p[0] == '>' && p[1] == '>') { lex_push(lx, TK_SHR, line, 0, 0, 0); p += 2; continue; }
        if (p[0] == '+' && p[1] == '=') { lex_push(lx, TK_PLUSEQ, line, 0, 0, 0); p += 2; continue; }
        if (p[0] == '-' && p[1] == '=') { lex_push(lx, TK_MINUSEQ, line, 0, 0, 0); p += 2; continue; }
        if (p[0] == '*' && p[1] == '=') { lex_push(lx, TK_MULEQ, line, 0, 0, 0); p += 2; continue; }
        if (p[0] == '/' && p[1] == '=') { lex_push(lx, TK_DIVEQ, line, 0, 0, 0); p += 2; continue; }

        char c = *p++;
        TokKind tk = TK_EOF;
        switch (c) {
        case '+': tk = TK_PLUS; break; case '-': tk = TK_MINUS; break;
        case '*': tk = TK_STAR; break; case '/': tk = TK_SLASH; break;
        case '%': tk = TK_MOD; break;  case '&': tk = TK_AMP; break;
        case '|': tk = TK_PIPE; break; case '^': tk = TK_CARET; break;
        case '~': tk = TK_TILDE; break;case '=': tk = TK_ASSIGN; break;
        case '<': tk = TK_LT; break;   case '>': tk = TK_GT; break;
        case '(': tk = TK_LPAREN; paren++; break;
        case ')': tk = TK_RPAREN; if (paren > 0) paren--; break;
        case '[': tk = TK_LBRACK; paren++; break;
        case ']': tk = TK_RBRACK; if (paren > 0) paren--; break;
        case '{': tk = TK_LBRACE; paren++; break;
        case '}': tk = TK_RBRACE; if (paren > 0) paren--; break;
        case ',': tk = TK_COMMA; break; case ':': tk = TK_COLON; break;
        case '.': tk = TK_DOT; break;   case ';': tk = TK_NEWLINE; break;
        default:
            py_err("SyntaxError: unexpected '%c' at line %d", c, line);
            return -1;
        }
        lex_push(lx, tk, line, 0, 0, 0);
    }

    if (lx->len > 0 && lx->toks[lx->len - 1].kind != TK_NEWLINE &&
        lx->toks[lx->len - 1].kind != TK_DEDENT) {
        lex_push(lx, TK_NEWLINE, line, 0, 0, 0);
    }
    while (indent_top > 0) {
        --indent_top;
        lex_push(lx, TK_DEDENT, line, 0, 0, 0);
    }
    lex_push(lx, TK_EOF, line, 0, 0, 0);
    return 0;
}

static void lex_free(Lexer *lx)
{
    for (int i = 0; i < lx->len; ++i) free(lx->toks[i].text);
    free(lx->toks);
}

/* --- AST --- */
typedef enum {
    AST_NUM_I, AST_NUM_F, AST_STR, AST_FSTR, AST_BOOL, AST_NONE, AST_VAR,
    AST_LIST, AST_TUPLE, AST_DICT, AST_COMP, AST_UNARY, AST_BINOP,
    AST_ATTR, AST_INDEX, AST_SLICE, AST_CALL, AST_LAMBDA, AST_TERNARY,
    AST_BLOCK, AST_EXPR_STMT, AST_ASSIGN, AST_AUGASSIGN,
    AST_IF, AST_WHILE, AST_FOR, AST_DEF, AST_CLASS,
    AST_RETURN, AST_BREAK, AST_CONT, AST_PASS,
    AST_IMPORT, AST_FROM_IMPORT, AST_TRY, AST_RAISE, AST_DEL, AST_GLOBAL
} AstKind;

struct AstNode {
    AstKind  kind;
    int      line;
    TokKind  op;
    int64_t  ival;
    double   fval;
    char    *name;
    AstNode *left;
    AstNode *right;
    AstNode *cond;
    AstNode **items;
    AstNode **keys;
    int      count;
    char   **params;
};

static AstNode *ast_new(AstKind k, int line)
{
    AstNode *n = (AstNode *)calloc(1, sizeof(AstNode));
    n->kind = k; n->line = line;
    return n;
}

/* --- Parser --- */
static Token *pk(Lexer *lx) { return &lx->toks[lx->pos]; }
static Token *nx(Lexer *lx) { return &lx->toks[lx->pos++]; }
static int match(Lexer *lx, TokKind k)
{
    if (pk(lx)->kind == k) { lx->pos++; return 1; }
    return 0;
}

static AstNode *parse_expr(Lexer *lx);
static AstNode *parse_stmt(Lexer *lx);
static AstNode *parse_block(Lexer *lx);

static AstNode *parse_atom(Lexer *lx)
{
    Token *t = pk(lx);
    if (t->kind == TK_INT)   { nx(lx); AstNode *n = ast_new(AST_NUM_I, t->line); n->ival = t->ival; return n; }
    if (t->kind == TK_FLOAT) { nx(lx); AstNode *n = ast_new(AST_NUM_F, t->line); n->fval = t->fval; return n; }
    if (t->kind == TK_STR || t->kind == TK_FSTR) {
        nx(lx);
        AstNode *n = ast_new(t->kind == TK_FSTR ? AST_FSTR : AST_STR, t->line);
        n->name = strdup(t->text ? t->text : "");
        return n;
    }
    if (t->kind == TK_TRUE || t->kind == TK_FALSE) {
        nx(lx); AstNode *n = ast_new(AST_BOOL, t->line); n->ival = (t->kind == TK_TRUE); return n;
    }
    if (t->kind == TK_NONE) { nx(lx); return ast_new(AST_NONE, t->line); }
    if (t->kind == TK_ID)   { nx(lx); AstNode *n = ast_new(AST_VAR, t->line); n->name = strdup(t->text); return n; }

    if (match(lx, TK_LPAREN)) {
        if (match(lx, TK_RPAREN)) return ast_new(AST_TUPLE, t->line);
        AstNode *first = parse_expr(lx);
        if (!first) return 0;
        if (match(lx, TK_COMMA)) {
            AstNode *tup = ast_new(AST_TUPLE, t->line);
            tup->items = (AstNode **)malloc(sizeof(AstNode *) * 32);
            tup->items[tup->count++] = first;
            while (pk(lx)->kind != TK_RPAREN && pk(lx)->kind != TK_EOF) {
                tup->items[tup->count++] = parse_expr(lx);
                if (!match(lx, TK_COMMA)) break;
            }
            if (!match(lx, TK_RPAREN)) return (AstNode *)py_err("SyntaxError: expected ')'");
            return tup;
        }
        if (!match(lx, TK_RPAREN)) return (AstNode *)py_err("SyntaxError: expected ')'");
        return first;
    }

    if (match(lx, TK_LBRACK)) {
        if (match(lx, TK_RBRACK)) return ast_new(AST_LIST, t->line);
        AstNode *first = parse_expr(lx);
        if (!first) return 0;
        if (match(lx, TK_FOR)) {
            /* List comprehension: [expr for var in iter (if cond)?] */
            Token *vt = nx(lx);
            if (vt->kind != TK_ID) return (AstNode *)py_err("SyntaxError in comprehension");
            if (!match(lx, TK_IN)) return (AstNode *)py_err("SyntaxError: expected 'in'");
            AstNode *iter = parse_expr(lx);
            AstNode *cond = 0;
            if (match(lx, TK_IF)) cond = parse_expr(lx);
            if (!match(lx, TK_RBRACK)) return (AstNode *)py_err("SyntaxError: expected ']'");
            AstNode *c = ast_new(AST_COMP, t->line);
            c->left = first; c->name = strdup(vt->text); c->right = iter; c->cond = cond;
            return c;
        }
        AstNode *lst = ast_new(AST_LIST, t->line);
        int cap = 16;
        lst->items = (AstNode **)malloc(sizeof(AstNode *) * (size_t)cap);
        lst->items[lst->count++] = first;
        while (match(lx, TK_COMMA)) {
            if (pk(lx)->kind == TK_RBRACK) break;
            if (lst->count >= cap) { cap *= 2; lst->items = (AstNode **)realloc(lst->items, sizeof(AstNode *) * (size_t)cap); }
            lst->items[lst->count++] = parse_expr(lx);
        }
        if (!match(lx, TK_RBRACK)) return (AstNode *)py_err("SyntaxError: expected ']'");
        return lst;
    }

    if (match(lx, TK_LBRACE)) {
        AstNode *d = ast_new(AST_DICT, t->line);
        int cap = 16;
        d->keys  = (AstNode **)malloc(sizeof(AstNode *) * (size_t)cap);
        d->items = (AstNode **)malloc(sizeof(AstNode *) * (size_t)cap);
        while (pk(lx)->kind != TK_RBRACE && pk(lx)->kind != TK_EOF) {
            AstNode *k = parse_expr(lx);
            if (!match(lx, TK_COLON)) return (AstNode *)py_err("SyntaxError: expected ':'");
            AstNode *v = parse_expr(lx);
            if (d->count >= cap) {
                cap *= 2;
                d->keys  = (AstNode **)realloc(d->keys, sizeof(AstNode *) * (size_t)cap);
                d->items = (AstNode **)realloc(d->items, sizeof(AstNode *) * (size_t)cap);
            }
            d->keys[d->count] = k;
            d->items[d->count] = v;
            d->count++;
            if (!match(lx, TK_COMMA)) break;
        }
        if (!match(lx, TK_RBRACE)) return (AstNode *)py_err("SyntaxError: expected '}'");
        return d;
    }

    if (match(lx, TK_LAMBDA)) {
        AstNode *fn = ast_new(AST_LAMBDA, t->line);
        fn->params = (char **)malloc(sizeof(char *) * 16);
        while (pk(lx)->kind == TK_ID) {
            fn->params[fn->count++] = strdup(nx(lx)->text);
            if (!match(lx, TK_COMMA)) break;
        }
        if (!match(lx, TK_COLON)) return (AstNode *)py_err("SyntaxError: expected ':' in lambda");
        fn->left = parse_expr(lx);
        return fn;
    }

    return (AstNode *)py_err("SyntaxError at line %d", t->line);
}

static AstNode *parse_postfix(Lexer *lx)
{
    AstNode *n = parse_atom(lx);
    while (n && !g_sig) {
        if (match(lx, TK_DOT)) {
            Token *id = nx(lx);
            if (id->kind != TK_ID) return (AstNode *)py_err("SyntaxError: expected attr");
            AstNode *a = ast_new(AST_ATTR, id->line);
            a->left = n; a->name = strdup(id->text);
            n = a;
        } else if (match(lx, TK_LPAREN)) {
            AstNode *c = ast_new(AST_CALL, pk(lx)->line);
            c->left = n;
            int cap = 8;
            c->items = (AstNode **)malloc(sizeof(AstNode *) * (size_t)cap);
            while (pk(lx)->kind != TK_RPAREN && pk(lx)->kind != TK_EOF) {
                if (c->count >= cap) { cap *= 2; c->items = (AstNode **)realloc(c->items, sizeof(AstNode *) * (size_t)cap); }
                c->items[c->count++] = parse_expr(lx);
                if (!match(lx, TK_COMMA)) break;
            }
            if (!match(lx, TK_RPAREN)) return (AstNode *)py_err("SyntaxError: expected ')'");
            n = c;
        } else if (match(lx, TK_LBRACK)) {
            AstNode *s1 = 0, *s2 = 0;
            if (pk(lx)->kind != TK_COLON) s1 = parse_expr(lx);
            if (match(lx, TK_COLON)) {
                if (pk(lx)->kind != TK_RBRACK) s2 = parse_expr(lx);
                if (!match(lx, TK_RBRACK)) return (AstNode *)py_err("SyntaxError: expected ']'");
                AstNode *sl = ast_new(AST_SLICE, pk(lx)->line);
                sl->left = n; sl->right = s1; sl->cond = s2;
                n = sl;
            } else {
                if (!match(lx, TK_RBRACK)) return (AstNode *)py_err("SyntaxError: expected ']'");
                AstNode *ix = ast_new(AST_INDEX, pk(lx)->line);
                ix->left = n; ix->right = s1;
                n = ix;
            }
        } else break;
    }
    return n;
}

static AstNode *parse_power(Lexer *lx)
{
    AstNode *l = parse_postfix(lx);
    if (l && match(lx, TK_POW)) {
        AstNode *n = ast_new(AST_BINOP, l->line);
        n->op = TK_POW; n->left = l; n->right = parse_power(lx);
        return n;
    }
    return l;
}

static AstNode *parse_unary(Lexer *lx)
{
    Token *t = pk(lx);
    if (match(lx, TK_MINUS) || match(lx, TK_PLUS) || match(lx, TK_TILDE)) {
        AstNode *n = ast_new(AST_UNARY, t->line);
        n->op = t->kind; n->left = parse_unary(lx);
        return n;
    }
    return parse_power(lx);
}

static AstNode *parse_mul(Lexer *lx)
{
    AstNode *l = parse_unary(lx);
    while (l && (pk(lx)->kind == TK_STAR || pk(lx)->kind == TK_SLASH ||
                 pk(lx)->kind == TK_FLOORDIV || pk(lx)->kind == TK_MOD)) {
        Token *op = nx(lx);
        AstNode *n = ast_new(AST_BINOP, op->line);
        n->op = op->kind; n->left = l; n->right = parse_unary(lx);
        l = n;
    }
    return l;
}

static AstNode *parse_add(Lexer *lx)
{
    AstNode *l = parse_mul(lx);
    while (l && (pk(lx)->kind == TK_PLUS || pk(lx)->kind == TK_MINUS)) {
        Token *op = nx(lx);
        AstNode *n = ast_new(AST_BINOP, op->line);
        n->op = op->kind; n->left = l; n->right = parse_mul(lx);
        l = n;
    }
    return l;
}

static AstNode *parse_shift(Lexer *lx)
{
    AstNode *l = parse_add(lx);
    while (l && (pk(lx)->kind == TK_SHL || pk(lx)->kind == TK_SHR)) {
        Token *op = nx(lx);
        AstNode *n = ast_new(AST_BINOP, op->line);
        n->op = op->kind; n->left = l; n->right = parse_add(lx);
        l = n;
    }
    return l;
}

static AstNode *parse_bitand(Lexer *lx)
{
    AstNode *l = parse_shift(lx);
    while (l && match(lx, TK_AMP)) {
        AstNode *n = ast_new(AST_BINOP, l->line);
        n->op = TK_AMP; n->left = l; n->right = parse_shift(lx);
        l = n;
    }
    return l;
}

static AstNode *parse_bitxor(Lexer *lx)
{
    AstNode *l = parse_bitand(lx);
    while (l && match(lx, TK_CARET)) {
        AstNode *n = ast_new(AST_BINOP, l->line);
        n->op = TK_CARET; n->left = l; n->right = parse_bitand(lx);
        l = n;
    }
    return l;
}

static AstNode *parse_bitor(Lexer *lx)
{
    AstNode *l = parse_bitxor(lx);
    while (l && match(lx, TK_PIPE)) {
        AstNode *n = ast_new(AST_BINOP, l->line);
        n->op = TK_PIPE; n->left = l; n->right = parse_bitxor(lx);
        l = n;
    }
    return l;
}

static AstNode *parse_cmp(Lexer *lx)
{
    AstNode *l = parse_bitor(lx);
    while (l) {
        TokKind k = pk(lx)->kind;
        if (k == TK_EQ || k == TK_NE || k == TK_LT || k == TK_LE || k == TK_GT || k == TK_GE || k == TK_IN || k == TK_IS) {
            Token *op = nx(lx);
            int neg = 0;
            if (k == TK_IS && match(lx, TK_NOT)) neg = 1;
            AstNode *n = ast_new(AST_BINOP, op->line);
            n->op = op->kind; n->ival = neg; n->left = l; n->right = parse_bitor(lx);
            l = n;
        } else if (k == TK_NOT && lx->pos + 1 < lx->len && lx->toks[lx->pos + 1].kind == TK_IN) {
            nx(lx); nx(lx);
            AstNode *n = ast_new(AST_BINOP, l->line);
            n->op = TK_IN; n->ival = 1; n->left = l; n->right = parse_bitor(lx);
            l = n;
        } else break;
    }
    return l;
}

static AstNode *parse_not(Lexer *lx)
{
    if (match(lx, TK_NOT)) {
        AstNode *n = ast_new(AST_UNARY, pk(lx)->line);
        n->op = TK_NOT; n->left = parse_not(lx);
        return n;
    }
    return parse_cmp(lx);
}

static AstNode *parse_and(Lexer *lx)
{
    AstNode *l = parse_not(lx);
    while (l && match(lx, TK_AND)) {
        AstNode *n = ast_new(AST_BINOP, l->line);
        n->op = TK_AND; n->left = l; n->right = parse_not(lx);
        l = n;
    }
    return l;
}

static AstNode *parse_or(Lexer *lx)
{
    AstNode *l = parse_and(lx);
    while (l && match(lx, TK_OR)) {
        AstNode *n = ast_new(AST_BINOP, l->line);
        n->op = TK_OR; n->left = l; n->right = parse_and(lx);
        l = n;
    }
    return l;
}

static AstNode *parse_expr(Lexer *lx)
{
    AstNode *t = parse_or(lx);
    if (t && match(lx, TK_IF)) {
        AstNode *c = parse_or(lx);
        if (!match(lx, TK_ELSE)) return (AstNode *)py_err("SyntaxError: expected 'else'");
        AstNode *e = parse_expr(lx);
        AstNode *n = ast_new(AST_TERNARY, t->line);
        n->left = t; n->cond = c; n->right = e;
        return n;
    }
    return t;
}

static AstNode *parse_expr_or_tuple(Lexer *lx)
{
    AstNode *first = parse_expr(lx);
    if (!first || pk(lx)->kind != TK_COMMA) return first;
    AstNode *tup = ast_new(AST_TUPLE, first->line);
    tup->items = (AstNode **)malloc(sizeof(AstNode *) * 32);
    tup->items[tup->count++] = first;
    while (match(lx, TK_COMMA)) {
        if (pk(lx)->kind == TK_NEWLINE || pk(lx)->kind == TK_ASSIGN || pk(lx)->kind == TK_EOF) break;
        tup->items[tup->count++] = parse_expr(lx);
    }
    return tup;
}

static AstNode *parse_block(Lexer *lx)
{
    if (!match(lx, TK_COLON)) return (AstNode *)py_err("SyntaxError: expected ':'");
    if (match(lx, TK_NEWLINE)) {
        if (!match(lx, TK_INDENT)) return (AstNode *)py_err("IndentationError: expected indent");
        AstNode *blk = ast_new(AST_BLOCK, pk(lx)->line);
        int cap = 16;
        blk->items = (AstNode **)malloc(sizeof(AstNode *) * (size_t)cap);
        while (pk(lx)->kind != TK_DEDENT && pk(lx)->kind != TK_EOF && !g_sig) {
            if (match(lx, TK_NEWLINE)) continue;
            if (blk->count >= cap) { cap *= 2; blk->items = (AstNode **)realloc(blk->items, sizeof(AstNode *) * (size_t)cap); }
            blk->items[blk->count++] = parse_stmt(lx);
        }
        match(lx, TK_DEDENT);
        return blk;
    }
    /* Single-line suite: if x: return 1 */
    AstNode *blk = ast_new(AST_BLOCK, pk(lx)->line);
    blk->items = (AstNode **)malloc(sizeof(AstNode *));
    blk->items[blk->count++] = parse_stmt(lx);
    return blk;
}

static AstNode *parse_stmt(Lexer *lx)
{
    while (match(lx, TK_NEWLINE)) {}
    Token *t = pk(lx);

    if (match(lx, TK_PASS))   { match(lx, TK_NEWLINE); return ast_new(AST_PASS, t->line); }
    if (match(lx, TK_BREAK))  { match(lx, TK_NEWLINE); return ast_new(AST_BREAK, t->line); }
    if (match(lx, TK_CONT))   { match(lx, TK_NEWLINE); return ast_new(AST_CONT, t->line); }
    if (match(lx, TK_RETURN)) {
        AstNode *n = ast_new(AST_RETURN, t->line);
        if (pk(lx)->kind != TK_NEWLINE && pk(lx)->kind != TK_EOF)
            n->left = parse_expr_or_tuple(lx);
        match(lx, TK_NEWLINE);
        return n;
    }
    if (match(lx, TK_RAISE)) {
        AstNode *n = ast_new(AST_RAISE, t->line);
        if (pk(lx)->kind != TK_NEWLINE && pk(lx)->kind != TK_EOF)
            n->left = parse_expr(lx);
        match(lx, TK_NEWLINE);
        return n;
    }
    if (match(lx, TK_DEL)) {
        AstNode *n = ast_new(AST_DEL, t->line);
        n->left = parse_expr(lx);
        match(lx, TK_NEWLINE);
        return n;
    }
    if (match(lx, TK_GLOBAL)) {
        AstNode *n = ast_new(AST_GLOBAL, t->line);
        n->name = strdup(nx(lx)->text);
        match(lx, TK_NEWLINE);
        return n;
    }
    if (match(lx, TK_IMPORT)) {
        AstNode *n = ast_new(AST_IMPORT, t->line);
        n->params = (char **)malloc(sizeof(char *) * 16);
        while (pk(lx)->kind == TK_ID) {
            n->params[n->count++] = strdup(nx(lx)->text);
            if (match(lx, TK_AS) && pk(lx)->kind == TK_ID) nx(lx);
            if (!match(lx, TK_COMMA)) break;
        }
        match(lx, TK_NEWLINE);
        return n;
    }
    if (match(lx, TK_FROM)) {
        AstNode *n = ast_new(AST_FROM_IMPORT, t->line);
        n->name = strdup(nx(lx)->text);
        if (!match(lx, TK_IMPORT)) return (AstNode *)py_err("SyntaxError: expected 'import'");
        n->params = (char **)malloc(sizeof(char *) * 16);
        while (pk(lx)->kind == TK_ID) {
            n->params[n->count++] = strdup(nx(lx)->text);
            if (!match(lx, TK_COMMA)) break;
        }
        match(lx, TK_NEWLINE);
        return n;
    }
    if (match(lx, TK_IF)) {
        AstNode *n = ast_new(AST_IF, t->line);
        n->cond = parse_expr(lx);
        n->left = parse_block(lx);
        AstNode *cur = n;
        while (match(lx, TK_ELIF)) {
            AstNode *el = ast_new(AST_IF, pk(lx)->line);
            el->cond = parse_expr(lx);
            el->left = parse_block(lx);
            cur->right = el;
            cur = el;
        }
        if (match(lx, TK_ELSE)) cur->right = parse_block(lx);
        return n;
    }
    if (match(lx, TK_WHILE)) {
        AstNode *n = ast_new(AST_WHILE, t->line);
        n->cond = parse_expr(lx);
        n->left = parse_block(lx);
        return n;
    }
    if (match(lx, TK_FOR)) {
        AstNode *n = ast_new(AST_FOR, t->line);
        n->params = (char **)malloc(sizeof(char *) * 8);
        while (pk(lx)->kind == TK_ID) {
            n->params[n->count++] = strdup(nx(lx)->text);
            if (!match(lx, TK_COMMA)) break;
        }
        if (!match(lx, TK_IN)) return (AstNode *)py_err("SyntaxError: expected 'in'");
        n->cond = parse_expr(lx);
        n->left = parse_block(lx);
        return n;
    }
    if (match(lx, TK_TRY)) {
        AstNode *n = ast_new(AST_TRY, t->line);
        n->left = parse_block(lx);
        if (match(lx, TK_EXCEPT)) {
            if (pk(lx)->kind == TK_ID) nx(lx);
            if (match(lx, TK_AS) && pk(lx)->kind == TK_ID) n->name = strdup(nx(lx)->text);
            n->right = parse_block(lx);
        }
        return n;
    }
    if (match(lx, TK_DEF)) {
        AstNode *n = ast_new(AST_DEF, t->line);
        n->name = strdup(nx(lx)->text);
        if (!match(lx, TK_LPAREN)) return (AstNode *)py_err("SyntaxError: expected '('");
        n->params = (char **)malloc(sizeof(char *) * 16);
        n->items  = (AstNode **)calloc(16, sizeof(AstNode *));
        while (pk(lx)->kind == TK_ID) {
            n->params[n->count] = strdup(nx(lx)->text);
            if (match(lx, TK_ASSIGN)) n->items[n->count] = parse_expr(lx);
            n->count++;
            if (!match(lx, TK_COMMA)) break;
        }
        if (!match(lx, TK_RPAREN)) return (AstNode *)py_err("SyntaxError: expected ')'");
        n->left = parse_block(lx);
        return n;
    }
    if (match(lx, TK_CLASS)) {
        AstNode *n = ast_new(AST_CLASS, t->line);
        n->name = strdup(nx(lx)->text);
        if (match(lx, TK_LPAREN)) {
            while (pk(lx)->kind != TK_RPAREN && pk(lx)->kind != TK_EOF) nx(lx);
            match(lx, TK_RPAREN);
        }
        n->left = parse_block(lx);
        return n;
    }

    AstNode *lhs = parse_expr_or_tuple(lx);
    if (!lhs) return 0;
    if (match(lx, TK_ASSIGN)) {
        AstNode *n = ast_new(AST_ASSIGN, t->line);
        n->left = lhs;
        n->right = parse_expr_or_tuple(lx);
        match(lx, TK_NEWLINE);
        return n;
    }
    TokKind ak = pk(lx)->kind;
    if (ak == TK_PLUSEQ || ak == TK_MINUSEQ || ak == TK_MULEQ || ak == TK_DIVEQ) {
        nx(lx);
        AstNode *n = ast_new(AST_AUGASSIGN, t->line);
        n->op = ak; n->left = lhs; n->right = parse_expr(lx);
        match(lx, TK_NEWLINE);
        return n;
    }
    match(lx, TK_NEWLINE);
    AstNode *s = ast_new(AST_EXPR_STMT, t->line);
    s->left = lhs;
    return s;
}

/* --- Evaluator --- */
static PyVal *eval_node(AstNode *n, PyEnv *env);
static PyVal *call_pyval(PyVal *fn, int argc, PyVal **argv);

static PyVal *env_get(PyEnv *env, const char *name)
{
    for (PyEnv *e = env; e; e = e->parent) {
        PyVal *v = dict_get(e->vars, name);
        if (v) return py_inc(v);
    }
    return 0;
}

static void env_set(PyEnv *env, const char *name, PyVal *val)
{
    dict_set(env->vars, name, val);
}

static int assign_target(AstNode *tgt, PyVal *val, PyEnv *env)
{
    if (tgt->kind == AST_VAR) {
        env_set(env, tgt->name, val);
        return 0;
    }
    if (tgt->kind == AST_TUPLE || tgt->kind == AST_LIST) {
        if (val->type != PY_LIST && val->type != PY_TUPLE) { py_err("TypeError: cannot unpack"); return -1; }
        if ((int)val->u.seq.len != tgt->count) { py_err("ValueError: unpack count mismatch"); return -1; }
        for (int i = 0; i < tgt->count; ++i) {
            if (assign_target(tgt->items[i], val->u.seq.items[i], env) != 0) return -1;
        }
        return 0;
    }
    if (tgt->kind == AST_INDEX) {
        PyVal *obj = eval_node(tgt->left, env);
        PyVal *idx = eval_node(tgt->right, env);
        if (!obj || !idx || g_sig) { py_dec(obj); py_dec(idx); return -1; }
        if (obj->type == PY_LIST && is_num(idx)) {
            int64_t i = as_int(idx);
            if (i < 0) i += (int64_t)obj->u.seq.len;
            if (i >= 0 && i < (int64_t)obj->u.seq.len) {
                py_dec(obj->u.seq.items[i]);
                obj->u.seq.items[i] = py_inc(val);
            } else py_err("IndexError");
        } else if (obj->type == PY_DICT && idx->type == PY_STR) {
            dict_set(obj, idx->u.str.s, val);
        } else {
            py_err("TypeError: item assignment");
        }
        py_dec(obj); py_dec(idx);
        return g_sig ? -1 : 0;
    }
    if (tgt->kind == AST_ATTR) {
        PyVal *obj = eval_node(tgt->left, env);
        if (!obj || g_sig) { py_dec(obj); return -1; }
        if (obj->type == PY_INST) dict_set(obj->u.inst.attrs, tgt->name, val);
        else if (obj->type == PY_CLASS) dict_set(obj->u.cls.attrs, tgt->name, val);
        else py_err("AttributeError: cannot set attribute");
        py_dec(obj);
        return g_sig ? -1 : 0;
    }
    py_err("SyntaxError: invalid assignment target");
    return -1;
}

static PyVal *eval_binop(TokKind op, PyVal *a, PyVal *b, int neg_flag)
{
    if (op == TK_EQ) return py_bool(py_eq(a, b));
    if (op == TK_NE) return py_bool(!py_eq(a, b));
    if (op == TK_IS) return py_bool(neg_flag ? (a != b) : (a == b));
    if (op == TK_IN) {
        int found = 0;
        if (b->type == PY_STR && a->type == PY_STR) found = (strstr(b->u.str.s, a->u.str.s) != 0);
        else if (b->type == PY_LIST || b->type == PY_TUPLE) {
            for (size_t i = 0; i < b->u.seq.len; ++i)
                if (py_eq(a, b->u.seq.items[i])) { found = 1; break; }
        } else if (b->type == PY_DICT && a->type == PY_STR) {
            found = (dict_get(b, a->u.str.s) != 0);
        } else return py_err("TypeError: 'in' requires iterable");
        return py_bool(neg_flag ? !found : found);
    }
    if (op == TK_LT || op == TK_LE || op == TK_GT || op == TK_GE) {
        int err = 0;
        int c = py_cmp(a, b, &err);
        if (err) return py_err("TypeError: unorderable types");
        if (op == TK_LT) return py_bool(c < 0);
        if (op == TK_LE) return py_bool(c <= 0);
        if (op == TK_GT) return py_bool(c > 0);
        return py_bool(c >= 0);
    }

    if (op == TK_PLUS && a->type == PY_STR && b->type == PY_STR) {
        size_t nl = a->u.str.len + b->u.str.len;
        PyVal *r = py_str_n(0, nl);
        memcpy(r->u.str.s, a->u.str.s, a->u.str.len);
        memcpy(r->u.str.s + a->u.str.len, b->u.str.s, b->u.str.len);
        r->u.str.s[nl] = '\0';
        return r;
    }
    if (op == TK_PLUS && a->type == PY_LIST && b->type == PY_LIST) {
        PyVal *r = py_list();
        for (size_t i = 0; i < a->u.seq.len; ++i) seq_push(r, a->u.seq.items[i]);
        for (size_t i = 0; i < b->u.seq.len; ++i) seq_push(r, b->u.seq.items[i]);
        return r;
    }
    if (op == TK_STAR && ((a->type == PY_STR && is_num(b)) || (is_num(a) && b->type == PY_STR))) {
        PyVal *s = (a->type == PY_STR) ? a : b;
        int64_t cnt = as_int((a->type == PY_STR) ? b : a);
        if (cnt <= 0) return py_str("");
        if (cnt > 4096) cnt = 4096;
        size_t nl = s->u.str.len * (size_t)cnt;
        PyVal *r = py_str_n(0, nl);
        for (int64_t i = 0; i < cnt; ++i)
            memcpy(r->u.str.s + (size_t)i * s->u.str.len, s->u.str.s, s->u.str.len);
        r->u.str.s[nl] = '\0';
        return r;
    }

    if (!is_num(a) || !is_num(b))
        return py_err("TypeError: unsupported operand types");

    if (a->type == PY_FLOAT || b->type == PY_FLOAT || op == TK_SLASH) {
        double da = as_double(a), db = as_double(b);
        switch (op) {
        case TK_PLUS:     return py_float(da + db);
        case TK_MINUS:    return py_float(da - db);
        case TK_STAR:     return py_float(da * db);
        case TK_SLASH:    if (db == 0.0) return py_err("ZeroDivisionError"); return py_float(da / db);
        case TK_FLOORDIV: if (db == 0.0) return py_err("ZeroDivisionError"); return py_float(floor(da / db));
        case TK_MOD:      if (db == 0.0) return py_err("ZeroDivisionError"); return py_float(fmod(da, db));
        case TK_POW:      return py_float(pow(da, db));
        default:          return py_err("TypeError: invalid float op");
        }
    }

    int64_t ia = as_int(a), ib = as_int(b);
    switch (op) {
    case TK_PLUS:     return py_int(ia + ib);
    case TK_MINUS:    return py_int(ia - ib);
    case TK_STAR:     return py_int(ia * ib);
    case TK_FLOORDIV: if (ib == 0) return py_err("ZeroDivisionError"); return py_int(ia / ib);
    case TK_MOD:      if (ib == 0) return py_err("ZeroDivisionError"); return py_int(ia % ib);
    case TK_POW:      return py_int((int64_t)pow((double)ia, (double)ib));
    case TK_AMP:      return py_int(ia & ib);
    case TK_PIPE:     return py_int(ia | ib);
    case TK_CARET:    return py_int(ia ^ ib);
    case TK_SHL:      return py_int(ia << ib);
    case TK_SHR:      return py_int(ia >> ib);
    default:          return py_err("TypeError: invalid int op");
    }
}

/* --- Built-in Methods for str/list/dict/file --- */
static PyVal *g_bound_self = 0;

static PyVal *meth_str_split(int argc, PyVal **argv)
{
    PyVal *s = g_bound_self;
    PyVal *res = py_list();
    const char *sep = (argc >= 1 && argv[0]->type == PY_STR) ? argv[0]->u.str.s : 0;
    const char *p = s->u.str.s;
    if (!sep) {
        while (*p) {
            while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') ++p;
            if (!*p) break;
            const char *st = p;
            while (*p && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') ++p;
            PyVal *w = py_str_n(st, (size_t)(p - st));
            seq_push(res, w); py_dec(w);
        }
    } else if (sep[0]) {
        size_t sl = strlen(sep);
        while (*p) {
            const char *f = strstr(p, sep);
            if (!f) { PyVal *w = py_str(p); seq_push(res, w); py_dec(w); break; }
            PyVal *w = py_str_n(p, (size_t)(f - p));
            seq_push(res, w); py_dec(w);
            p = f + sl;
            if (!*p) { PyVal *e = py_str(""); seq_push(res, e); py_dec(e); break; }
        }
    }
    return res;
}

static PyVal *meth_str_strip(int argc, PyVal **argv)
{
    (void)argc; (void)argv;
    const char *s = g_bound_self->u.str.s;
    size_t a = 0, b = g_bound_self->u.str.len;
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\n' || s[a] == '\r')) ++a;
    while (b > a && (s[b-1] == ' ' || s[b-1] == '\t' || s[b-1] == '\n' || s[b-1] == '\r')) --b;
    return py_str_n(s + a, b - a);
}

static PyVal *meth_str_upper(int argc, PyVal **argv)
{
    (void)argc; (void)argv;
    PyVal *r = py_str_n(g_bound_self->u.str.s, g_bound_self->u.str.len);
    for (size_t i = 0; i < r->u.str.len; ++i)
        if (r->u.str.s[i] >= 'a' && r->u.str.s[i] <= 'z') r->u.str.s[i] -= 32;
    return r;
}

static PyVal *meth_str_lower(int argc, PyVal **argv)
{
    (void)argc; (void)argv;
    PyVal *r = py_str_n(g_bound_self->u.str.s, g_bound_self->u.str.len);
    for (size_t i = 0; i < r->u.str.len; ++i)
        if (r->u.str.s[i] >= 'A' && r->u.str.s[i] <= 'Z') r->u.str.s[i] += 32;
    return r;
}

static PyVal *meth_str_join(int argc, PyVal **argv)
{
    if (argc < 1 || (argv[0]->type != PY_LIST && argv[0]->type != PY_TUPLE))
        return py_err("TypeError: join() requires list");
    PyVal *lst = argv[0];
    size_t tot = 0, sepl = g_bound_self->u.str.len;
    for (size_t i = 0; i < lst->u.seq.len; ++i) {
        if (lst->u.seq.items[i]->type != PY_STR) return py_err("TypeError: join() expects str items");
        tot += lst->u.seq.items[i]->u.str.len + (i > 0 ? sepl : 0);
    }
    PyVal *r = py_str_n(0, tot);
    size_t pos = 0;
    for (size_t i = 0; i < lst->u.seq.len; ++i) {
        if (i > 0 && sepl > 0) { memcpy(r->u.str.s + pos, g_bound_self->u.str.s, sepl); pos += sepl; }
        size_t l = lst->u.seq.items[i]->u.str.len;
        memcpy(r->u.str.s + pos, lst->u.seq.items[i]->u.str.s, l);
        pos += l;
    }
    r->u.str.s[pos] = '\0';
    return r;
}

static PyVal *meth_str_find(int argc, PyVal **argv)
{
    if (argc < 1 || argv[0]->type != PY_STR) return py_int(-1);
    const char *f = strstr(g_bound_self->u.str.s, argv[0]->u.str.s);
    return py_int(f ? (int64_t)(f - g_bound_self->u.str.s) : -1);
}

static PyVal *meth_str_replace(int argc, PyVal **argv)
{
    if (argc < 2 || argv[0]->type != PY_STR || argv[1]->type != PY_STR) return py_err("TypeError");
    const char *s = g_bound_self->u.str.s, *a = argv[0]->u.str.s, *b = argv[1]->u.str.s;
    size_t al = strlen(a), bl = strlen(b);
    if (al == 0) return py_inc(g_bound_self);
    char out[2048]; size_t pos = 0;
    while (*s && pos + 2 < sizeof(out)) {
        if (strncmp(s, a, al) == 0) {
            size_t cp = (pos + bl < sizeof(out)) ? bl : (sizeof(out) - 1 - pos);
            memcpy(out + pos, b, cp); pos += cp; s += al;
        } else out[pos++] = *s++;
    }
    out[pos] = '\0';
    return py_str(out);
}

static PyVal *meth_list_append(int argc, PyVal **argv)
{
    if (argc >= 1) seq_push(g_bound_self, argv[0]);
    return g_none;
}

static PyVal *meth_list_pop(int argc, PyVal **argv)
{
    PyVal *l = g_bound_self;
    if (l->u.seq.len == 0) return py_err("IndexError: pop from empty list");
    int64_t idx = (argc >= 1 && is_num(argv[0])) ? as_int(argv[0]) : ((int64_t)l->u.seq.len - 1);
    if (idx < 0) idx += (int64_t)l->u.seq.len;
    if (idx < 0 || idx >= (int64_t)l->u.seq.len) return py_err("IndexError");
    PyVal *ret = l->u.seq.items[idx];
    for (size_t i = (size_t)idx; i + 1 < l->u.seq.len; ++i) l->u.seq.items[i] = l->u.seq.items[i + 1];
    l->u.seq.len--;
    return ret;
}

static PyVal *meth_list_sort(int argc, PyVal **argv)
{
    (void)argc; (void)argv;
    PyVal *l = g_bound_self;
    for (size_t i = 0; i < l->u.seq.len; ++i) {
        for (size_t j = i + 1; j < l->u.seq.len; ++j) {
            int err = 0;
            if (py_cmp(l->u.seq.items[i], l->u.seq.items[j], &err) > 0 && !err) {
                PyVal *tmp = l->u.seq.items[i];
                l->u.seq.items[i] = l->u.seq.items[j];
                l->u.seq.items[j] = tmp;
            }
        }
    }
    return g_none;
}

static PyVal *meth_dict_keys(int argc, PyVal **argv)
{
    (void)argc; (void)argv;
    PyVal *r = py_list();
    for (size_t i = 0; i < g_bound_self->u.dict.len; ++i) {
        PyVal *k = py_str(g_bound_self->u.dict.ents[i].key);
        seq_push(r, k); py_dec(k);
    }
    return r;
}

static PyVal *meth_dict_values(int argc, PyVal **argv)
{
    (void)argc; (void)argv;
    PyVal *r = py_list();
    for (size_t i = 0; i < g_bound_self->u.dict.len; ++i) seq_push(r, g_bound_self->u.dict.ents[i].val);
    return r;
}

static PyVal *meth_dict_items(int argc, PyVal **argv)
{
    (void)argc; (void)argv;
    PyVal *r = py_list();
    for (size_t i = 0; i < g_bound_self->u.dict.len; ++i) {
        PyVal *t = py_tuple();
        PyVal *k = py_str(g_bound_self->u.dict.ents[i].key);
        seq_push(t, k); seq_push(t, g_bound_self->u.dict.ents[i].val);
        py_dec(k); seq_push(r, t); py_dec(t);
    }
    return r;
}

static PyVal *meth_dict_get(int argc, PyVal **argv)
{
    if (argc < 1 || argv[0]->type != PY_STR) return g_none;
    PyVal *v = dict_get(g_bound_self, argv[0]->u.str.s);
    if (v) return py_inc(v);
    return (argc >= 2) ? py_inc(argv[1]) : g_none;
}

static PyVal *meth_file_read(int argc, PyVal **argv)
{
    (void)argc; (void)argv;
    if (g_bound_self->u.file.closed) return py_str("");
    size_t cap = 4096, len = 0;
    char *buf = (char *)malloc(cap);
    for (;;) {
        if (len + 512 >= cap) { cap *= 2; buf = (char *)realloc(buf, cap); }
        int64_t r = sys_read(g_bound_self->u.file.fd, buf + len, 512);
        if (r <= 0) break;
        len += (size_t)r;
    }
    PyVal *s = py_str_n(buf, len);
    free(buf);
    return s;
}

static PyVal *meth_file_write(int argc, PyVal **argv)
{
    if (argc < 1 || argv[0]->type != PY_STR || g_bound_self->u.file.closed) return py_int(0);
    int64_t r = sys_write(g_bound_self->u.file.fd, argv[0]->u.str.s, argv[0]->u.str.len);
    return py_int(r);
}

static PyVal *meth_file_close(int argc, PyVal **argv)
{
    (void)argc; (void)argv;
    if (!g_bound_self->u.file.closed) {
        sys_close(g_bound_self->u.file.fd);
        g_bound_self->u.file.closed = 1;
    }
    return g_none;
}

static PyVal *make_cfunc(const char *name, PyCFunc fn)
{
    PyVal *v = py_alloc(PY_CFUNC);
    v->u.cfn.name = name;
    v->u.cfn.fn = fn;
    return v;
}

/* --- Builtins --- */
static PyVal *bi_print(int argc, PyVal **argv)
{
    for (int i = 0; i < argc; ++i) {
        if (i > 0) sys_write(1, " ", 1);
        PyVal *s = py_to_str(argv[i]);
        if (s->u.str.len > 0) sys_write(1, s->u.str.s, s->u.str.len);
        py_dec(s);
    }
    sys_write(1, "\n", 1);
    return g_none;
}

static PyVal *bi_input(int argc, PyVal **argv)
{
    if (argc >= 1) {
        PyVal *s = py_to_str(argv[0]);
        if (s->u.str.len > 0) sys_write(1, s->u.str.s, s->u.str.len);
        py_dec(s);
    }
    char line[512];
    if (!fgets_stdin(line, sizeof(line))) return py_str("");
    size_t l = strlen(line);
    if (l > 0 && line[l - 1] == '\n') line[--l] = '\0';
    return py_str_n(line, l);
}

static PyVal *bi_len(int argc, PyVal **argv)
{
    if (argc != 1) return py_err("TypeError: len() takes 1 argument");
    PyVal *v = argv[0];
    if (v->type == PY_STR) return py_int((int64_t)v->u.str.len);
    if (v->type == PY_LIST || v->type == PY_TUPLE) return py_int((int64_t)v->u.seq.len);
    if (v->type == PY_DICT) return py_int((int64_t)v->u.dict.len);
    return py_err("TypeError: object has no len()");
}

static PyVal *bi_range(int argc, PyVal **argv)
{
    int64_t start = 0, stop = 0, step = 1;
    if (argc == 1) stop = as_int(argv[0]);
    else if (argc == 2) { start = as_int(argv[0]); stop = as_int(argv[1]); }
    else if (argc == 3) { start = as_int(argv[0]); stop = as_int(argv[1]); step = as_int(argv[2]); }
    else return py_err("TypeError: range() args");
    if (step == 0) return py_err("ValueError: range() step 0");
    PyVal *r = py_list();
    for (int64_t i = start; (step > 0) ? (i < stop) : (i > stop); i += step) {
        PyVal *iv = py_int(i); seq_push(r, iv); py_dec(iv);
        if (r->u.seq.len > 10000) break;
    }
    return r;
}

static PyVal *bi_int(int argc, PyVal **argv)
{
    if (argc == 0) return py_int(0);
    PyVal *v = argv[0];
    if (v->type == PY_STR) return py_int(strtoll_simple(v->u.str.s, 0, argc >= 2 ? (int)as_int(argv[1]) : 10));
    if (is_num(v)) return py_int(as_int(v));
    return py_err("ValueError: int()");
}

static PyVal *bi_float(int argc, PyVal **argv)
{
    if (argc == 0) return py_float(0.0);
    PyVal *v = argv[0];
    if (v->type == PY_STR) return py_float(strtod_simple(v->u.str.s, 0));
    if (is_num(v)) return py_float(as_double(v));
    return py_err("ValueError: float()");
}

static PyVal *bi_str(int argc, PyVal **argv)   { return (argc == 0) ? py_str("") : py_to_str(argv[0]); }
static PyVal *bi_bool(int argc, PyVal **argv)  { return py_bool(argc > 0 && py_truthy(argv[0])); }
static PyVal *bi_list(int argc, PyVal **argv)
{
    PyVal *r = py_list();
    if (argc == 0) return r;
    PyVal *a = argv[0];
    if (a->type == PY_LIST || a->type == PY_TUPLE) {
        for (size_t i = 0; i < a->u.seq.len; ++i) seq_push(r, a->u.seq.items[i]);
    } else if (a->type == PY_STR) {
        for (size_t i = 0; i < a->u.str.len; ++i) { PyVal *c = py_str_n(a->u.str.s + i, 1); seq_push(r, c); py_dec(c); }
    }
    return r;
}

static PyVal *bi_type(int argc, PyVal **argv)
{
    if (argc != 1) return g_none;
    static const char *names[] = {"NoneType","bool","int","float","str","list","tuple","dict","function","builtin","type","object","module","file"};
    return py_str(names[argv[0]->type]);
}

static PyVal *bi_abs(int argc, PyVal **argv)
{
    if (argc != 1 || !is_num(argv[0])) return py_err("TypeError: abs()");
    if (argv[0]->type == PY_FLOAT) return py_float(fabs(argv[0]->u.fval));
    int64_t v = as_int(argv[0]); return py_int(v < 0 ? -v : v);
}

static PyVal *bi_min_max(int argc, PyVal **argv, int is_max)
{
    PyVal **arr = argv; size_t n = (size_t)argc;
    if (argc == 1 && (argv[0]->type == PY_LIST || argv[0]->type == PY_TUPLE)) {
        arr = argv[0]->u.seq.items; n = argv[0]->u.seq.len;
    }
    if (n == 0) return py_err("ValueError: empty sequence");
    PyVal *best = arr[0];
    for (size_t i = 1; i < n; ++i) {
        int err = 0;
        int c = py_cmp(arr[i], best, &err);
        if (err) return py_err("TypeError");
        if (is_max ? (c > 0) : (c < 0)) best = arr[i];
    }
    return py_inc(best);
}
static PyVal *bi_min(int argc, PyVal **argv) { return bi_min_max(argc, argv, 0); }
static PyVal *bi_max(int argc, PyVal **argv) { return bi_min_max(argc, argv, 1); }

static PyVal *bi_sum(int argc, PyVal **argv)
{
    if (argc < 1 || (argv[0]->type != PY_LIST && argv[0]->type != PY_TUPLE)) return py_err("TypeError: sum()");
    PyVal *acc = py_int(0);
    for (size_t i = 0; i < argv[0]->u.seq.len; ++i) {
        PyVal *nxt = eval_binop(TK_PLUS, acc, argv[0]->u.seq.items[i], 0);
        py_dec(acc);
        if (!nxt) return 0;
        acc = nxt;
    }
    return acc;
}

static PyVal *bi_enumerate(int argc, PyVal **argv)
{
    if (argc < 1 || (argv[0]->type != PY_LIST && argv[0]->type != PY_TUPLE)) return py_err("TypeError");
    PyVal *r = py_list();
    int64_t start = (argc >= 2 && is_num(argv[1])) ? as_int(argv[1]) : 0;
    for (size_t i = 0; i < argv[0]->u.seq.len; ++i) {
        PyVal *t = py_tuple(), *ix = py_int(start + (int64_t)i);
        seq_push(t, ix); seq_push(t, argv[0]->u.seq.items[i]);
        py_dec(ix); seq_push(r, t); py_dec(t);
    }
    return r;
}

static PyVal *bi_sorted(int argc, PyVal **argv)
{
    if (argc < 1) return py_err("TypeError");
    PyVal *r = bi_list(1, argv);
    g_bound_self = r;
    meth_list_sort(0, 0);
    return r;
}

static PyVal *bi_chr(int argc, PyVal **argv)
{
    if (argc != 1 || !is_num(argv[0])) return py_err("TypeError: chr()");
    char c = (char)as_int(argv[0]);
    return py_str_n(&c, 1);
}

static PyVal *bi_ord(int argc, PyVal **argv)
{
    if (argc != 1 || argv[0]->type != PY_STR || argv[0]->u.str.len < 1) return py_err("TypeError: ord()");
    return py_int((unsigned char)argv[0]->u.str.s[0]);
}

static PyVal *bi_open(int argc, PyVal **argv)
{
    if (argc < 1 || argv[0]->type != PY_STR) return py_err("TypeError: open(path, mode)");
    const char *mode = (argc >= 2 && argv[1]->type == PY_STR) ? argv[1]->u.str.s : "r";
    int fl = O_RDONLY;
    if (strchr(mode, 'w')) fl = O_WRONLY | O_CREAT | O_TRUNC;
    else if (strchr(mode, 'a')) fl = O_WRONLY | O_CREAT | O_APPEND;
    else if (strchr(mode, '+')) fl = O_RDWR | O_CREAT;
    int fd = sys_open(argv[0]->u.str.s, fl);
    if (fd < 0) return py_err("OSError: cannot open '%s'", argv[0]->u.str.s);
    PyVal *f = py_alloc(PY_FILE);
    f->u.file.fd = fd;
    return f;
}

static PyVal *bi_exit(int argc, PyVal **argv)
{
    int code = (argc >= 1 && is_num(argv[0])) ? (int)as_int(argv[0]) : 0;
    sys_exit(code);
}

/* --- Built-in Modules: math, time, os, random, gfx, net --- */
static PyVal *m_math_sin(int argc, PyVal **argv)   { return py_float(sin(as_double(argv[0]))); (void)argc; }
static PyVal *m_math_cos(int argc, PyVal **argv)   { return py_float(cos(as_double(argv[0]))); (void)argc; }
static PyVal *m_math_sqrt(int argc, PyVal **argv)  { return py_float(sqrt(as_double(argv[0]))); (void)argc; }
static PyVal *m_math_floor(int argc, PyVal **argv) { return py_int((int64_t)floor(as_double(argv[0]))); (void)argc; }
static PyVal *m_math_ceil(int argc, PyVal **argv)  { return py_int((int64_t)ceil(as_double(argv[0]))); (void)argc; }
static PyVal *m_math_pow(int argc, PyVal **argv)   { return (argc >= 2) ? py_float(pow(as_double(argv[0]), as_double(argv[1]))) : g_none; }

static PyVal *m_time_sleep(int argc, PyVal **argv)
{
    if (argc >= 1 && is_num(argv[0])) sys_sleep((uint64_t)(as_double(argv[0]) * 1000.0));
    return g_none;
}
static PyVal *m_time_ticks_ms(int argc, PyVal **argv) { (void)argc; (void)argv; return py_int((int64_t)sys_uptime()); }

static PyVal *m_os_listdir(int argc, PyVal **argv)
{
    const char *path = (argc >= 1 && argv[0]->type == PY_STR) ? argv[0]->u.str.s : "/";
    static DirEntry ents[200];
    int n = sys_readdir(path, ents, 200);
    if (n < 0) return py_err("OSError: listdir('%s')", path);
    PyVal *r = py_list();
    for (int i = 0; i < n; ++i) { PyVal *s = py_str(ents[i].name); seq_push(r, s); py_dec(s); }
    return r;
}
static PyVal *m_os_mkdir(int argc, PyVal **argv)  { return py_int(argc >= 1 ? sys_mkdir(argv[0]->u.str.s) : -1); }
static PyVal *m_os_remove(int argc, PyVal **argv) { return py_int(argc >= 1 ? sys_unlink(argv[0]->u.str.s) : -1); }
static PyVal *m_os_getpid(int argc, PyVal **argv) { (void)argc; (void)argv; return py_int((int64_t)sys_getpid()); }

static PyVal *m_rand_randint(int argc, PyVal **argv)
{
    if (argc < 2) return py_int(0);
    int64_t a = as_int(argv[0]), b = as_int(argv[1]);
    if (b < a) return py_int(a);
    return py_int(a + (int64_t)(sys_rand() % (uint64_t)(b - a + 1)));
}
static PyVal *m_rand_random(int argc, PyVal **argv)
{
    (void)argc; (void)argv;
    return py_float((double)(sys_rand() & 0xFFFFFFFFULL) / 4294967296.0);
}
static PyVal *m_rand_choice(int argc, PyVal **argv)
{
    if (argc < 1 || argv[0]->u.seq.len == 0) return g_none;
    return py_inc(argv[0]->u.seq.items[sys_rand() % argv[0]->u.seq.len]);
}

static UWindow g_py_win = { -1, 0, 0, 0 };
static PyVal *m_gfx_open(int argc, PyVal **argv)
{
    const char *t = (argc >= 1 && argv[0]->type == PY_STR) ? argv[0]->u.str.s : "Python GFX";
    int32_t w = (argc >= 2 && is_num(argv[1])) ? (int32_t)as_int(argv[1]) : 400;
    int32_t h = (argc >= 3 && is_num(argv[2])) ? (int32_t)as_int(argv[2]) : 300;
    return py_int(uwin_open(&g_py_win, t, w, h));
}
static PyVal *m_gfx_clear(int argc, PyVal **argv)  { uwin_clear(&g_py_win, argc >= 1 ? (uint32_t)as_int(argv[0]) : 0); return g_none; }
static PyVal *m_gfx_pixel(int argc, PyVal **argv)  { if (argc >= 3) uwin_pixel(&g_py_win, (int32_t)as_int(argv[0]), (int32_t)as_int(argv[1]), (uint32_t)as_int(argv[2])); return g_none; }
static PyVal *m_gfx_rect(int argc, PyVal **argv)   { if (argc >= 5) uwin_rect(&g_py_win, (int32_t)as_int(argv[0]), (int32_t)as_int(argv[1]), (int32_t)as_int(argv[2]), (int32_t)as_int(argv[3]), (uint32_t)as_int(argv[4])); return g_none; }
static PyVal *m_gfx_circle(int argc, PyVal **argv) { if (argc >= 4) uwin_circle(&g_py_win, (int32_t)as_int(argv[0]), (int32_t)as_int(argv[1]), (int32_t)as_int(argv[2]), (uint32_t)as_int(argv[3])); return g_none; }
static PyVal *m_gfx_text(int argc, PyVal **argv)   { if (argc >= 5) { PyVal *s = py_to_str(argv[4]); uwin_text(&g_py_win, (int32_t)as_int(argv[0]), (int32_t)as_int(argv[1]), (uint32_t)as_int(argv[2]), (uint32_t)as_int(argv[3]), s->u.str.s); py_dec(s); } return g_none; }
static PyVal *m_gfx_flush(int argc, PyVal **argv)  { (void)argc; (void)argv; uwin_flush(&g_py_win); return g_none; }
static PyVal *m_gfx_beep(int argc, PyVal **argv)   { if (argc >= 2) sys_audio_beep((uint32_t)as_int(argv[0]), (uint32_t)as_int(argv[1])); return g_none; }
static PyVal *m_gfx_poll(int argc, PyVal **argv)
{
    (void)argc; (void)argv;
    WinEvent ev;
    if (uwin_poll(&g_py_win, &ev) <= 0) return g_none;
    PyVal *t = py_tuple();
    PyVal *v0 = py_int(ev.type), *v1 = py_int(ev.key), *v2 = py_int(ev.x), *v3 = py_int(ev.y);
    seq_push(t, v0); seq_push(t, v1); seq_push(t, v2); seq_push(t, v3);
    py_dec(v0); py_dec(v1); py_dec(v2); py_dec(v3);
    return t;
}
static PyVal *m_gfx_close(int argc, PyVal **argv)  { (void)argc; (void)argv; uwin_destroy(&g_py_win); return g_none; }

static PyVal *m_net_http_get(int argc, PyVal **argv)
{
    if (argc < 1 || argv[0]->type != PY_STR) return py_err("TypeError: http_get(url)");
    char *buf = (char *)malloc(16384);
    size_t blen = 0;
    int st = sys_net_http_get(argv[0]->u.str.s, buf, 16384, &blen);
    PyVal *t = py_tuple(), *sv = py_int(st), *bv = py_str_n(buf, blen);
    seq_push(t, sv); seq_push(t, bv);
    py_dec(sv); py_dec(bv); free(buf);
    return t;
}

static PyVal *load_builtin_module(const char *name)
{
    PyVal *m = py_alloc(PY_MODULE);
    m->u.mod.name = name;
    m->u.mod.attrs = py_dict();
    PyVal *d = m->u.mod.attrs;

    if (strcmp(name, "math") == 0) {
        PyVal *pi = py_float(3.14159265358979323846), *e = py_float(2.718281828459045);
        dict_set(d, "pi", pi); dict_set(d, "e", e); py_dec(pi); py_dec(e);
        PyVal *f;
        f = make_cfunc("sin", m_math_sin); dict_set(d, "sin", f); py_dec(f);
        f = make_cfunc("cos", m_math_cos); dict_set(d, "cos", f); py_dec(f);
        f = make_cfunc("sqrt", m_math_sqrt); dict_set(d, "sqrt", f); py_dec(f);
        f = make_cfunc("floor", m_math_floor); dict_set(d, "floor", f); py_dec(f);
        f = make_cfunc("ceil", m_math_ceil); dict_set(d, "ceil", f); py_dec(f);
        f = make_cfunc("pow", m_math_pow); dict_set(d, "pow", f); py_dec(f);
        return m;
    }
    if (strcmp(name, "time") == 0) {
        PyVal *f;
        f = make_cfunc("sleep", m_time_sleep); dict_set(d, "sleep", f); py_dec(f);
        f = make_cfunc("ticks_ms", m_time_ticks_ms); dict_set(d, "ticks_ms", f); py_dec(f);
        f = make_cfunc("time", m_time_ticks_ms); dict_set(d, "time", f); py_dec(f);
        return m;
    }
    if (strcmp(name, "os") == 0) {
        PyVal *f;
        f = make_cfunc("listdir", m_os_listdir); dict_set(d, "listdir", f); py_dec(f);
        f = make_cfunc("mkdir", m_os_mkdir); dict_set(d, "mkdir", f); py_dec(f);
        f = make_cfunc("remove", m_os_remove); dict_set(d, "remove", f); py_dec(f);
        f = make_cfunc("getpid", m_os_getpid); dict_set(d, "getpid", f); py_dec(f);
        return m;
    }
    if (strcmp(name, "random") == 0) {
        PyVal *f;
        f = make_cfunc("randint", m_rand_randint); dict_set(d, "randint", f); py_dec(f);
        f = make_cfunc("random", m_rand_random); dict_set(d, "random", f); py_dec(f);
        f = make_cfunc("choice", m_rand_choice); dict_set(d, "choice", f); py_dec(f);
        return m;
    }
    if (strcmp(name, "gfx") == 0) {
        PyVal *f;
        f = make_cfunc("open", m_gfx_open); dict_set(d, "open", f); py_dec(f);
        f = make_cfunc("clear", m_gfx_clear); dict_set(d, "clear", f); py_dec(f);
        f = make_cfunc("pixel", m_gfx_pixel); dict_set(d, "pixel", f); py_dec(f);
        f = make_cfunc("rect", m_gfx_rect); dict_set(d, "rect", f); py_dec(f);
        f = make_cfunc("circle", m_gfx_circle); dict_set(d, "circle", f); py_dec(f);
        f = make_cfunc("text", m_gfx_text); dict_set(d, "text", f); py_dec(f);
        f = make_cfunc("flush", m_gfx_flush); dict_set(d, "flush", f); py_dec(f);
        f = make_cfunc("poll", m_gfx_poll); dict_set(d, "poll", f); py_dec(f);
        f = make_cfunc("beep", m_gfx_beep); dict_set(d, "beep", f); py_dec(f);
        f = make_cfunc("close", m_gfx_close); dict_set(d, "close", f); py_dec(f);
        return m;
    }
    if (strcmp(name, "net") == 0) {
        PyVal *f = make_cfunc("http_get", m_net_http_get); dict_set(d, "http_get", f); py_dec(f);
        return m;
    }
    py_dec(m);
    return py_err("ModuleNotFoundError: No module named '%s'", name);
}

static PyVal *call_pyval(PyVal *fn, int argc, PyVal **argv)
{
    if (fn->type == PY_CFUNC) return fn->u.cfn.fn(argc, argv);

    if (fn->type == PY_FUNC) {
        PyEnv *call_env = env_new(fn->u.fn.closure);
        for (int i = 0; i < fn->u.fn.nparams; ++i) {
            if (i < argc) {
                env_set(call_env, fn->u.fn.params[i], argv[i]);
            } else if (fn->u.fn.defaults && fn->u.fn.defaults[i]) {
                PyVal *dv = eval_node(fn->u.fn.defaults[i], fn->u.fn.closure);
                if (!dv) { env_dec(call_env); return 0; }
                env_set(call_env, fn->u.fn.params[i], dv);
                py_dec(dv);
            } else {
                env_dec(call_env);
                return py_err("TypeError: missing argument '%s'", fn->u.fn.params[i]);
            }
        }
        PyVal *res = eval_node(fn->u.fn.body, call_env);
        env_dec(call_env);
        if (g_sig == SIG_RETURN) {
            g_sig = SIG_NONE;
            PyVal *rv = g_sig_val ? g_sig_val : g_none;
            g_sig_val = 0;
            return rv;
        }
        if (fn->u.fn.is_lambda) return res;
        py_dec(res);
        return g_sig ? 0 : g_none;
    }

    if (fn->type == PY_CLASS) {
        PyVal *inst = py_alloc(PY_INST);
        inst->u.inst.cls = py_inc(fn);
        inst->u.inst.attrs = py_dict();
        PyVal *init = dict_get(fn->u.cls.attrs, "__init__");
        if (init && init->type == PY_FUNC) {
            PyVal *args2[17];
            args2[0] = inst;
            for (int i = 0; i < argc && i < 16; ++i) args2[i + 1] = argv[i];
            PyVal *r = call_pyval(init, argc + 1, args2);
            py_dec(r);
            if (g_sig) { py_dec(inst); return 0; }
        }
        return inst;
    }

    return py_err("TypeError: object is not callable");
}

static PyVal *eval_fstr(const char *tmpl, PyEnv *env)
{
    char out[2048]; size_t pos = 0;
    const char *p = tmpl;
    while (*p && pos + 2 < sizeof(out)) {
        if (*p == '{') {
            if (p[1] == '{') { out[pos++] = '{'; p += 2; continue; }
            ++p;
            const char *st = p;
            int dep = 1;
            while (*p && dep > 0) { if (*p == '{') dep++; else if (*p == '}') dep--; if (dep > 0) ++p; }
            size_t elen = (size_t)(p - st);
            if (*p == '}') ++p;
            char *ebuf = (char *)malloc(elen + 1);
            memcpy(ebuf, st, elen); ebuf[elen] = '\0';
            Lexer lx;
            if (lex_tokenize(&lx, ebuf) == 0) {
                AstNode *expr = parse_expr(&lx);
                if (expr && !g_sig) {
                    PyVal *val = eval_node(expr, env);
                    if (val) {
                        PyVal *sv = py_to_str(val);
                        size_t cp = (pos + sv->u.str.len < sizeof(out)) ? sv->u.str.len : (sizeof(out) - 1 - pos);
                        memcpy(out + pos, sv->u.str.s, cp); pos += cp;
                        py_dec(sv); py_dec(val);
                    }
                }
            }
            lex_free(&lx); free(ebuf);
            if (g_sig) return 0;
        } else if (*p == '}' && p[1] == '}') {
            out[pos++] = '}'; p += 2;
        } else {
            out[pos++] = *p++;
        }
    }
    out[pos] = '\0';
    return py_str(out);
}

static PyVal *eval_node(AstNode *n, PyEnv *env)
{
    if (!n || g_sig) return 0;
    switch (n->kind) {
    case AST_NONE:  return g_none;
    case AST_BOOL:  return py_bool((int)n->ival);
    case AST_NUM_I: return py_int(n->ival);
    case AST_NUM_F: return py_float(n->fval);
    case AST_STR:   return py_str(n->name);
    case AST_FSTR:  return eval_fstr(n->name, env);
    case AST_PASS:  return g_none;
    case AST_BREAK: g_sig = SIG_BREAK; return 0;
    case AST_CONT:  g_sig = SIG_CONTINUE; return 0;
    case AST_GLOBAL: return g_none;

    case AST_VAR: {
        PyVal *v = env_get(env, n->name);
        if (!v) return py_err("NameError: name '%s' is not defined (line %d)", n->name, n->line);
        return v;
    }
    case AST_LIST:
    case AST_TUPLE: {
        PyVal *s = (n->kind == AST_LIST) ? py_list() : py_tuple();
        for (int i = 0; i < n->count; ++i) {
            PyVal *it = eval_node(n->items[i], env);
            if (!it) { py_dec(s); return 0; }
            seq_push(s, it); py_dec(it);
        }
        return s;
    }
    case AST_DICT: {
        PyVal *d = py_dict();
        for (int i = 0; i < n->count; ++i) {
            PyVal *k = eval_node(n->keys[i], env);
            PyVal *v = eval_node(n->items[i], env);
            if (!k || !v) { py_dec(k); py_dec(v); py_dec(d); return 0; }
            PyVal *ks = py_to_str(k);
            dict_set(d, ks->u.str.s, v);
            py_dec(ks); py_dec(k); py_dec(v);
        }
        return d;
    }
    case AST_COMP: {
        PyVal *it = eval_node(n->right, env);
        if (!it) return 0;
        if (it->type != PY_LIST && it->type != PY_TUPLE) { py_dec(it); return py_err("TypeError: not iterable"); }
        PyVal *r = py_list();
        PyEnv *cenv = env_new(env);
        for (size_t i = 0; i < it->u.seq.len; ++i) {
            env_set(cenv, n->name, it->u.seq.items[i]);
            if (n->cond) {
                PyVal *cv = eval_node(n->cond, cenv);
                if (!cv) { py_dec(r); py_dec(it); env_dec(cenv); return 0; }
                int ok = py_truthy(cv); py_dec(cv);
                if (!ok) continue;
            }
            PyVal *val = eval_node(n->left, cenv);
            if (!val) { py_dec(r); py_dec(it); env_dec(cenv); return 0; }
            seq_push(r, val); py_dec(val);
        }
        env_dec(cenv); py_dec(it);
        return r;
    }
    case AST_UNARY: {
        PyVal *v = eval_node(n->left, env);
        if (!v) return 0;
        if (n->op == TK_NOT) { PyVal *r = py_bool(!py_truthy(v)); py_dec(v); return r; }
        if (!is_num(v)) { py_dec(v); return py_err("TypeError: unary op"); }
        if (n->op == TK_MINUS) { PyVal *r = (v->type == PY_FLOAT) ? py_float(-v->u.fval) : py_int(-as_int(v)); py_dec(v); return r; }
        if (n->op == TK_TILDE) { PyVal *r = py_int(~as_int(v)); py_dec(v); return r; }
        return v;
    }
    case AST_BINOP: {
        if (n->op == TK_AND) {
            PyVal *a = eval_node(n->left, env); if (!a) return 0;
            if (!py_truthy(a)) return a;
            py_dec(a); return eval_node(n->right, env);
        }
        if (n->op == TK_OR) {
            PyVal *a = eval_node(n->left, env); if (!a) return 0;
            if (py_truthy(a)) return a;
            py_dec(a); return eval_node(n->right, env);
        }
        PyVal *a = eval_node(n->left, env);  if (!a) return 0;
        PyVal *b = eval_node(n->right, env); if (!b) { py_dec(a); return 0; }
        PyVal *r = eval_binop(n->op, a, b, (int)n->ival);
        py_dec(a); py_dec(b);
        return r;
    }
    case AST_TERNARY: {
        PyVal *c = eval_node(n->cond, env); if (!c) return 0;
        int ok = py_truthy(c); py_dec(c);
        return eval_node(ok ? n->left : n->right, env);
    }
    case AST_INDEX: {
        PyVal *o = eval_node(n->left, env), *ix = eval_node(n->right, env);
        if (!o || !ix) { py_dec(o); py_dec(ix); return 0; }
        PyVal *res = 0;
        if (o->type == PY_LIST || o->type == PY_TUPLE) {
            int64_t i = as_int(ix);
            if (i < 0) i += (int64_t)o->u.seq.len;
            if (i >= 0 && i < (int64_t)o->u.seq.len) res = py_inc(o->u.seq.items[i]);
            else res = py_err("IndexError");
        } else if (o->type == PY_STR) {
            int64_t i = as_int(ix);
            if (i < 0) i += (int64_t)o->u.str.len;
            if (i >= 0 && i < (int64_t)o->u.str.len) res = py_str_n(o->u.str.s + i, 1);
            else res = py_err("IndexError");
        } else if (o->type == PY_DICT && ix->type == PY_STR) {
            PyVal *v = dict_get(o, ix->u.str.s);
            res = v ? py_inc(v) : py_err("KeyError: '%s'", ix->u.str.s);
        } else res = py_err("TypeError: unsubscriptable");
        py_dec(o); py_dec(ix);
        return res;
    }
    case AST_SLICE: {
        PyVal *o = eval_node(n->left, env);
        if (!o) return 0;
        int64_t len = (o->type == PY_STR) ? (int64_t)o->u.str.len : (int64_t)o->u.seq.len;
        int64_t a = 0, b = len;
        if (n->right) { PyVal *va = eval_node(n->right, env); if (!va) { py_dec(o); return 0; } a = as_int(va); py_dec(va); }
        if (n->cond)  { PyVal *vb = eval_node(n->cond, env);  if (!vb) { py_dec(o); return 0; } b = as_int(vb); py_dec(vb); }
        if (a < 0) a += len; if (a < 0) a = 0; if (a > len) a = len;
        if (b < 0) b += len; if (b < 0) b = 0; if (b > len) b = len;
        PyVal *res = 0;
        if (o->type == PY_STR) res = (b > a) ? py_str_n(o->u.str.s + a, (size_t)(b - a)) : py_str("");
        else if (o->type == PY_LIST || o->type == PY_TUPLE) {
            res = (o->type == PY_LIST) ? py_list() : py_tuple();
            for (int64_t i = a; i < b; ++i) seq_push(res, o->u.seq.items[i]);
        } else res = py_err("TypeError: slice");
        py_dec(o);
        return res;
    }
    case AST_ATTR: {
        PyVal *o = eval_node(n->left, env);
        if (!o) return 0;
        PyVal *res = 0;
        if (o->type == PY_MODULE) {
            PyVal *v = dict_get(o->u.mod.attrs, n->name);
            res = v ? py_inc(v) : py_err("AttributeError: '%s'", n->name);
        } else if (o->type == PY_CLASS) {
            PyVal *v = dict_get(o->u.cls.attrs, n->name);
            res = v ? py_inc(v) : py_err("AttributeError: '%s'", n->name);
        } else if (o->type == PY_INST) {
            PyVal *v = dict_get(o->u.inst.attrs, n->name);
            if (!v) v = dict_get(o->u.inst.cls->u.cls.attrs, n->name);
            res = v ? py_inc(v) : py_err("AttributeError: '%s'", n->name);
        } else {
            res = py_err("AttributeError: '%s'", n->name);
        }
        py_dec(o);
        return res;
    }
    case AST_CALL: {
        /* Special handling for method calls obj.method(...) */
        if (n->left->kind == AST_ATTR) {
            PyVal *obj = eval_node(n->left->left, env);
            if (!obj) return 0;
            const char *mname = n->left->name;
            PyVal *argv[16]; int argc = 0;
            for (int i = 0; i < n->count && i < 16; ++i) {
                argv[i] = eval_node(n->items[i], env);
                if (!argv[i]) { for (int k = 0; k < i; ++k) py_dec(argv[k]); py_dec(obj); return 0; }
                argc++;
            }
            PyVal *res = 0;
            PyCFunc cfn = 0;
            if (obj->type == PY_STR) {
                if (strcmp(mname, "split") == 0) cfn = meth_str_split;
                else if (strcmp(mname, "strip") == 0) cfn = meth_str_strip;
                else if (strcmp(mname, "upper") == 0) cfn = meth_str_upper;
                else if (strcmp(mname, "lower") == 0) cfn = meth_str_lower;
                else if (strcmp(mname, "join") == 0)  cfn = meth_str_join;
                else if (strcmp(mname, "find") == 0)  cfn = meth_str_find;
                else if (strcmp(mname, "replace") == 0) cfn = meth_str_replace;
            } else if (obj->type == PY_LIST) {
                if (strcmp(mname, "append") == 0) cfn = meth_list_append;
                else if (strcmp(mname, "pop") == 0) cfn = meth_list_pop;
                else if (strcmp(mname, "sort") == 0) cfn = meth_list_sort;
            } else if (obj->type == PY_DICT) {
                if (strcmp(mname, "keys") == 0) cfn = meth_dict_keys;
                else if (strcmp(mname, "values") == 0) cfn = meth_dict_values;
                else if (strcmp(mname, "items") == 0) cfn = meth_dict_items;
                else if (strcmp(mname, "get") == 0) cfn = meth_dict_get;
            } else if (obj->type == PY_FILE) {
                if (strcmp(mname, "read") == 0) cfn = meth_file_read;
                else if (strcmp(mname, "write") == 0) cfn = meth_file_write;
                else if (strcmp(mname, "close") == 0) cfn = meth_file_close;
            }
            if (cfn) {
                g_bound_self = obj;
                res = cfn(argc, argv);
            } else if (obj->type == PY_INST) {
                PyVal *attr = dict_get(obj->u.inst.attrs, mname);
                if (attr) res = call_pyval(attr, argc, argv);
                else {
                    PyVal *m = dict_get(obj->u.inst.cls->u.cls.attrs, mname);
                    if (m && m->type == PY_FUNC) {
                        PyVal *margv[17]; margv[0] = obj;
                        for (int i = 0; i < argc && i < 16; ++i) margv[i + 1] = argv[i];
                        res = call_pyval(m, argc + 1, margv);
                    } else res = py_err("AttributeError: '%s'", mname);
                }
            } else if (obj->type == PY_MODULE) {
                PyVal *m = dict_get(obj->u.mod.attrs, mname);
                res = m ? call_pyval(m, argc, argv) : py_err("AttributeError: '%s'", mname);
            } else {
                res = py_err("AttributeError: '%s'", mname);
            }
            for (int i = 0; i < argc; ++i) py_dec(argv[i]);
            py_dec(obj);
            return res;
        }
        PyVal *fn = eval_node(n->left, env);
        if (!fn) return 0;
        PyVal *argv[16]; int argc = 0;
        for (int i = 0; i < n->count && i < 16; ++i) {
            argv[i] = eval_node(n->items[i], env);
            if (!argv[i]) { for (int k = 0; k < i; ++k) py_dec(argv[k]); py_dec(fn); return 0; }
            argc++;
        }
        PyVal *res = call_pyval(fn, argc, argv);
        for (int i = 0; i < argc; ++i) py_dec(argv[i]);
        py_dec(fn);
        return res;
    }
    case AST_LAMBDA:
    case AST_DEF: {
        PyVal *fn = py_alloc(PY_FUNC);
        fn->u.fn.name = n->name;
        fn->u.fn.params = n->params;
        fn->u.fn.defaults = (n->kind == AST_DEF) ? n->items : 0;
        fn->u.fn.nparams = n->count;
        fn->u.fn.body = n->left;
        fn->u.fn.closure = env; env->ref++;
        fn->u.fn.is_lambda = (n->kind == AST_LAMBDA);
        if (n->kind == AST_DEF) { env_set(env, n->name, fn); py_dec(fn); return g_none; }
        return fn;
    }
    case AST_CLASS: {
        PyVal *c = py_alloc(PY_CLASS);
        c->u.cls.name = strdup(n->name);
        c->u.cls.attrs = py_dict();
        PyEnv *cenv = env_new(env);
        PyVal *r = eval_node(n->left, cenv);
        py_dec(r);
        /* Copy defined class methods/fields */
        for (size_t i = 0; i < cenv->vars->u.dict.len; ++i)
            dict_set(c->u.cls.attrs, cenv->vars->u.dict.ents[i].key, cenv->vars->u.dict.ents[i].val);
        env_dec(cenv);
        env_set(env, n->name, c);
        py_dec(c);
        return g_none;
    }
    case AST_BLOCK: {
        PyVal *last = py_inc(g_none);
        for (int i = 0; i < n->count && !g_sig; ++i) {
            py_dec(last);
            last = eval_node(n->items[i], env);
        }
        return last;
    }
    case AST_EXPR_STMT: return eval_node(n->left, env);
    case AST_ASSIGN: {
        PyVal *v = eval_node(n->right, env);
        if (!v) return 0;
        assign_target(n->left, v, env);
        py_dec(v);
        return g_sig ? 0 : g_none;
    }
    case AST_AUGASSIGN: {
        PyVal *cur = eval_node(n->left, env);
        PyVal *rhs = eval_node(n->right, env);
        if (!cur || !rhs) { py_dec(cur); py_dec(rhs); return 0; }
        TokKind bop = TK_PLUS;
        if (n->op == TK_MINUSEQ) bop = TK_MINUS;
        else if (n->op == TK_MULEQ) bop = TK_STAR;
        else if (n->op == TK_DIVEQ) bop = TK_SLASH;
        PyVal *nv = eval_binop(bop, cur, rhs, 0);
        py_dec(cur); py_dec(rhs);
        if (!nv) return 0;
        assign_target(n->left, nv, env);
        py_dec(nv);
        return g_sig ? 0 : g_none;
    }
    case AST_IF: {
        PyVal *c = eval_node(n->cond, env); if (!c) return 0;
        int ok = py_truthy(c); py_dec(c);
        if (ok) return eval_node(n->left, env);
        if (n->right) return eval_node(n->right, env);
        return g_none;
    }
    case AST_WHILE: {
        for (;;) {
            PyVal *c = eval_node(n->cond, env); if (!c) return 0;
            int ok = py_truthy(c); py_dec(c);
            if (!ok) break;
            PyVal *r = eval_node(n->left, env);
            py_dec(r);
            if (g_sig == SIG_BREAK) { g_sig = SIG_NONE; break; }
            if (g_sig == SIG_CONTINUE) { g_sig = SIG_NONE; continue; }
            if (g_sig) return 0;
        }
        return g_none;
    }
    case AST_FOR: {
        PyVal *it = eval_node(n->cond, env); if (!it) return 0;
        size_t len = (it->type == PY_STR) ? it->u.str.len
                   : ((it->type == PY_DICT) ? it->u.dict.len : it->u.seq.len);
        for (size_t i = 0; i < len; ++i) {
            PyVal *elem = 0;
            if (it->type == PY_STR) elem = py_str_n(it->u.str.s + i, 1);
            else if (it->type == PY_DICT) elem = py_str(it->u.dict.ents[i].key);
            else if (it->type == PY_LIST || it->type == PY_TUPLE) elem = py_inc(it->u.seq.items[i]);
            else { py_dec(it); return py_err("TypeError: not iterable"); }

            if (n->count == 1) {
                env_set(env, n->params[0], elem);
            } else if ((elem->type == PY_LIST || elem->type == PY_TUPLE) && (int)elem->u.seq.len == n->count) {
                for (int k = 0; k < n->count; ++k) env_set(env, n->params[k], elem->u.seq.items[k]);
            } else { py_dec(elem); py_dec(it); return py_err("ValueError: unpack"); }
            py_dec(elem);

            PyVal *r = eval_node(n->left, env);
            py_dec(r);
            if (g_sig == SIG_BREAK) { g_sig = SIG_NONE; break; }
            if (g_sig == SIG_CONTINUE) { g_sig = SIG_NONE; continue; }
            if (g_sig) { py_dec(it); return 0; }
        }
        py_dec(it);
        return g_none;
    }
    case AST_RETURN: {
        PyVal *rv = n->left ? eval_node(n->left, env) : py_inc(g_none);
        if (!rv && g_sig == SIG_ERR) return 0;
        g_sig = SIG_RETURN; g_sig_val = rv;
        return 0;
    }
    case AST_RAISE: {
        if (n->left) {
            PyVal *v = eval_node(n->left, env);
            if (v) { py_to_str_buf(v, g_err_msg, sizeof(g_err_msg), 0); py_dec(v); }
        } else strncpy(g_err_msg, "RuntimeError", sizeof(g_err_msg));
        g_sig = SIG_ERR;
        return 0;
    }
    case AST_TRY: {
        PyVal *r = eval_node(n->left, env);
        py_dec(r);
        if (g_sig == SIG_ERR) {
            g_sig = SIG_NONE;
            if (n->name) { PyVal *ev = py_str(g_err_msg); env_set(env, n->name, ev); py_dec(ev); }
            if (n->right) { PyVal *er = eval_node(n->right, env); py_dec(er); }
        }
        return g_sig ? 0 : g_none;
    }
    case AST_IMPORT: {
        for (int i = 0; i < n->count; ++i) {
            PyVal *m = load_builtin_module(n->params[i]);
            if (!m) return 0;
            env_set(env, n->params[i], m);
            py_dec(m);
        }
        return g_none;
    }
    case AST_FROM_IMPORT: {
        PyVal *m = load_builtin_module(n->name);
        if (!m) return 0;
        for (int i = 0; i < n->count; ++i) {
            PyVal *v = dict_get(m->u.mod.attrs, n->params[i]);
            if (!v) { py_dec(m); return py_err("ImportError: cannot import '%s'", n->params[i]); }
            env_set(env, n->params[i], v);
        }
        py_dec(m);
        return g_none;
    }
    case AST_DEL: {
        if (n->left->kind == AST_VAR) dict_del(env->vars, n->left->name);
        return g_none;
    }
    default:
        return g_none;
    }
}

static void init_runtime(void)
{
    g_none  = py_alloc(PY_NONE);
    g_true  = py_alloc(PY_BOOL); g_true->u.ival = 1;
    g_false = py_alloc(PY_BOOL); g_false->u.ival = 0;
    g_globals = env_new(0);

    struct { const char *n; PyCFunc f; } bis[] = {
        {"print", bi_print}, {"input", bi_input}, {"len", bi_len}, {"range", bi_range},
        {"int", bi_int}, {"float", bi_float}, {"str", bi_str}, {"bool", bi_bool},
        {"list", bi_list}, {"type", bi_type}, {"abs", bi_abs}, {"min", bi_min},
        {"max", bi_max}, {"sum", bi_sum}, {"enumerate", bi_enumerate}, {"sorted", bi_sorted},
        {"chr", bi_chr}, {"ord", bi_ord}, {"open", bi_open}, {"exit", bi_exit}
    };
    for (size_t i = 0; i < sizeof(bis) / sizeof(bis[0]); ++i) {
        PyVal *fv = make_cfunc(bis[i].n, bis[i].f);
        env_set(g_globals, bis[i].n, fv);
        py_dec(fv);
    }
}

static int run_code(const char *src, int print_expr)
{
    g_sig = SIG_NONE; g_sig_val = 0; g_err_msg[0] = '\0';
    Lexer lx;
    if (lex_tokenize(&lx, src) != 0) {
        printf("Error: %s\n", g_err_msg);
        lex_free(&lx);
        return -1;
    }
    while (pk(&lx)->kind != TK_EOF && !g_sig) {
        while (match(&lx, TK_NEWLINE)) {}
        if (pk(&lx)->kind == TK_EOF) break;
        AstNode *st = parse_stmt(&lx);
        if (!st || g_sig) break;
        PyVal *res = eval_node(st, g_globals);
        if (print_expr && st->kind == AST_EXPR_STMT && res && res != g_none && !g_sig) {
            char buf[512];
            py_to_str_buf(res, buf, sizeof(buf), 1);
            printf("%s\n", buf);
        }
        py_dec(res);
    }
    if (g_sig == SIG_ERR) {
        printf("Traceback: %s\n", g_err_msg);
        lex_free(&lx);
        return -1;
    }
    lex_free(&lx);
    return 0;
}

int main(int argc, char **argv)
{
    init_runtime();

    if (argc >= 3 && strcmp(argv[1], "-c") == 0) {
        return (run_code(argv[2], 0) == 0) ? 0 : 1;
    }

    if (argc >= 2) {
        int fd = sys_open(argv[1], O_RDONLY);
        if (fd < 0) {
            printf("py: cannot open '%s'\n", argv[1]);
            return 1;
        }
        size_t cap = 4096, len = 0;
        char *buf = (char *)malloc(cap);
        for (;;) {
            if (len + 512 >= cap) { cap *= 2; buf = (char *)realloc(buf, cap); }
            int64_t r = sys_read(fd, buf + len, 512);
            if (r <= 0) break;
            len += (size_t)r;
        }
        buf[len] = '\0';
        sys_close(fd);
        int rc = run_code(buf, 0);
        free(buf);
        return (rc == 0) ? 0 : 1;
    }

    /* Interactive REPL */
    printf("MariniOS Python 3.0 (Ring-3 ELF, SSE2 float, VFS/FAT32 + gfx)\n");
    printf("Type 'exit()' or Ctrl+D to quit.\n");

    char acc[2048];
    acc[0] = '\0';
    int in_block = 0;
    for (;;) {
        printf(in_block ? "... " : ">>> ");
        char line[256];
        if (!fgets_stdin(line, sizeof(line))) {
            printf("\n");
            break;
        }
        size_t l = strlen(line);
        if (!in_block) {
            if (l > 0 && (line[l - 1] == '\n')) line[l - 1] = '\0';
            size_t tlen = strlen(line);
            if (tlen == 0) continue;
            if (tlen > 0 && line[tlen - 1] == ':') {
                snprintf(acc, sizeof(acc), "%s\n", line);
                in_block = 1;
                continue;
            }
            run_code(line, 1);
        } else {
            if (l == 1 && line[0] == '\n') {
                run_code(acc, 0);
                acc[0] = '\0';
                in_block = 0;
            } else {
                size_t cur = strlen(acc);
                if (cur + l + 1 < sizeof(acc)) {
                    memcpy(acc + cur, line, l + 1);
                }
            }
        }
    }
    return 0;
}
