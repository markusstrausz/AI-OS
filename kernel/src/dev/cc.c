#include "dev/cc.h"
#include "fs/vfs.h"
#include "lib/kstring.h"
#include "mm/heap.h"

/* =========================================================================
 * AI-OS Native Self-Contained x86-64 C Compiler -> Ring-3 ELF64
 * Supports:
 *   - int, long, char, void, pointers (*), 1D arrays, #include/#define
 *   - functions (System V AMD64 ABI up to 6 args), recursion, main() -> sys_exit
 *   - if/else, while, for, break, continue, return, blocks {}
 *   - + - * / % & | ^ << >> == != < <= > >= && || ! = += -= ++ -- &var *ptr []
 *   - built-ins: print(), prints(), print_int(), printf(), sleep_ms(), yield(), getpid(), uptime(), exit()
 * ========================================================================= */

#define CC_CODE_CAP   49152
#define CC_DATA_CAP   16384
#define CC_MAX_VARS   64
#define CC_MAX_FUNCS  128
#define CC_MAX_PATCH  1024
#define CC_MAX_DEFS   128
#define CC_MAX_TYPES  64
#define CC_MAX_STRUCT_FIELDS 32
#define ELF_VBASE     0x400000ULL
/* Fixed places in the program image, so every address is known while compiling:
 * headers, global variables, strings, code */
#define CC_GLOB_OFF   0x80u
#define CC_DATA_OFF   (CC_GLOB_OFF + CC_MAX_VARS * 8u)
#define CC_CODE_OFF   (CC_DATA_OFF + CC_DATA_CAP)

typedef enum {
    TK_EOF = 0, TK_NUM, TK_STR, TK_ID,
    TK_INT, TK_LONG, TK_CHAR, TK_VOID,
    TK_IF, TK_ELSE, TK_WHILE, TK_FOR, TK_RETURN, TK_BREAK, TK_CONT,
    TK_EQ, TK_NE, TK_LE, TK_GE, TK_AND, TK_OR, TK_SHL, TK_SHR,
    TK_INC, TK_DEC, TK_PLUSEQ, TK_MINUSEQ,
    TK_TYPEDEF, TK_ENUM, TK_STRUCT, TK_UNION, TK_SWITCH, TK_CASE,
    TK_DEFAULT, TK_SIZEOF, TK_DOT
} TokKind;

typedef enum {
    TY_INT = 0,
    TY_CHAR,
    TY_PTR,
    TY_CHAR_ARR,
    TY_INT_ARR,
    TY_STRUCT
} VarType;

typedef struct {
    char    name[32];
    VarType type;
    int32_t bp_off;   /* negative offset from RBP */
    int     is_global;
    int32_t glob_off; /* offset into data/bss if global */
    int32_t struct_id;
    int32_t struct_size;
} VarSym;

typedef struct {
    char     name[32];
    uint32_t code_off;
    int      defined;
    int      is_builtin;
} FuncSym;

typedef struct {
    uint32_t patch_off;
    uint32_t func_idx;
} CallPatch;

typedef struct {
    uint32_t patch_off;
    int      kind; /* 0 = break, 1 = continue */
    int      depth;
} LoopPatch;

typedef struct {
    char    name[32];
    int64_t val;
} DefSym;

typedef struct {
    char name[32];
    VarType base;
} TypedefSym;

typedef struct {
    char name[32];
    char field_name[CC_MAX_STRUCT_FIELDS][32];
    VarType field_type[CC_MAX_STRUCT_FIELDS];
    int32_t field_off[CC_MAX_STRUCT_FIELDS];
    int field_cnt;
    int32_t size;
} StructSym;

typedef struct {
    const char *p;
    int         line;
    TokKind     tok;
    int64_t     num;
    char        str[256];
    int         str_len;

    uint8_t    *code;
    uint32_t    code_len;
    uint8_t    *globs;
    uint8_t    *rodata;
    uint32_t    rodata_len;

    VarSym      locals[CC_MAX_VARS];
    int         local_cnt;
    int32_t     stack_sz;

    VarSym      globals[CC_MAX_VARS];
    int         global_cnt;
    uint32_t    bss_bytes;

    FuncSym     funcs[CC_MAX_FUNCS];
    int         func_cnt;
    CallPatch   patches[CC_MAX_PATCH];
    int         patch_cnt;

    LoopPatch   lpatches[CC_MAX_PATCH];
    int         lpatch_cnt;
    int         loop_depth;
    uint32_t    ret_patches[CC_MAX_VARS];
    int         ret_patch_cnt;

    DefSym      defs[CC_MAX_DEFS];
    int         def_cnt;
    TypedefSym  typedefs[CC_MAX_TYPES];
    int         typedef_cnt;
    StructSym   structs[CC_MAX_TYPES];
    int         struct_cnt;

    uint32_t    rt_print_off;
    uint32_t    rt_print_int_off;
    uint32_t    rt_syscall_off;

    int         had_err;
    char        err_msg[160];
} CC;

static void cc_error(CC *c, const char *msg)
{
    if (c->had_err) return;
    c->had_err = 1;
    ksnprintf(c->err_msg, sizeof(c->err_msg), "Line %d: %s", c->line, msg);
}

/* --- Emitters --- */
static void em8(CC *c, uint8_t b)
{
    if (c->code_len + 1 >= CC_CODE_CAP) { cc_error(c, "code buffer overflow"); return; }
    c->code[c->code_len++] = b;
}

static void em16(CC *c, uint16_t v)
{
    em8(c, (uint8_t)(v & 0xFF));
    em8(c, (uint8_t)(v >> 8));
}

static void em32(CC *c, uint32_t v)
{
    em16(c, (uint16_t)(v & 0xFFFF));
    em16(c, (uint16_t)(v >> 16));
}

static void em64(CC *c, uint64_t v)
{
    em32(c, (uint32_t)(v & 0xFFFFFFFFu));
    em32(c, (uint32_t)(v >> 32));
}

static void patch32(CC *c, uint32_t off, uint32_t val)
{
    if (off + 4 > CC_CODE_CAP) { cc_error(c, "code buffer overflow"); return; }
    c->code[off]     = (uint8_t)(val & 0xFFu);
    c->code[off + 1] = (uint8_t)((val >> 8) & 0xFFu);
    c->code[off + 2] = (uint8_t)((val >> 16) & 0xFFu);
    c->code[off + 3] = (uint8_t)((val >> 24) & 0xFFu);
}

static uint32_t add_rodata(CC *c, const void *data, size_t len)
{
    if (c->rodata_len + len > CC_DATA_CAP) {
        cc_error(c, "rodata overflow");
        return 0;
    }
    uint32_t off = c->rodata_len;
    kmemcpy(c->rodata + off, data, len);
    c->rodata_len += (uint32_t)len;
    return off;
}

/* mov rax, imm64 */
static void em_mov_rax_imm64(CC *c, uint64_t imm) { em8(c, 0x48); em8(c, 0xB8); em64(c, imm); }
/* push rax / pop rax / pop rcx */
static void em_push_rax(CC *c) { em8(c, 0x50); }
static void em_pop_rax(CC *c)  { em8(c, 0x58); }
static void em_pop_rcx(CC *c)  { em8(c, 0x59); }

/* mov rax, [rbp + disp32] */
static void em_load_local(CC *c, int32_t disp, int is_byte)
{
    if (is_byte) {
        /* movsx rax, byte [rbp+disp32] */
        em8(c, 0x48); em8(c, 0x0F); em8(c, 0xBE); em8(c, 0x85); em32(c, (uint32_t)disp);
    } else {
        em8(c, 0x48); em8(c, 0x8B); em8(c, 0x85); em32(c, (uint32_t)disp);
    }
}

/* lea rax, [rbp + disp32] */
static void em_lea_local(CC *c, int32_t disp)
{
    em8(c, 0x48); em8(c, 0x8D); em8(c, 0x85); em32(c, (uint32_t)disp);
}

/* mov [rcx], rax / al */
static void em_store_rcx_rax(CC *c, int is_byte)
{
    if (is_byte) {
        em8(c, 0x88); em8(c, 0x01); /* mov [rcx], al */
    } else {
        em8(c, 0x48); em8(c, 0x89); em8(c, 0x01); /* mov [rcx], rax */
    }
}

/* mov rax, [rax] / movsx rax, byte [rax] */
static void em_deref_rax(CC *c, int is_byte)
{
    if (is_byte) {
        em8(c, 0x48); em8(c, 0x0F); em8(c, 0xBE); em8(c, 0x00);
    } else {
        em8(c, 0x48); em8(c, 0x8B); em8(c, 0x00);
    }
}

/* --- Lexer --- */
static int is_id_start(char ch) { return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_'; }
static int is_id_char(char ch)  { return is_id_start(ch) || (ch >= '0' && ch <= '9'); }

static void skip_ws_comments(CC *c)
{
    for (;;) {
        while (*c->p == ' ' || *c->p == '\t' || *c->p == '\r' || *c->p == '\n') {
            if (*c->p == '\n') c->line++;
            c->p++;
        }
        if (c->p[0] == '/' && c->p[1] == '/') {
            while (*c->p && *c->p != '\n') c->p++;
            continue;
        }
        if (c->p[0] == '/' && c->p[1] == '*') {
            c->p += 2;
            while (*c->p && !(c->p[0] == '*' && c->p[1] == '/')) {
                if (*c->p == '\n') c->line++;
                c->p++;
            }
            if (*c->p) c->p += 2;
            continue;
        }
        if (c->p[0] == '#') {
            c->p++;
            while (*c->p == ' ' || *c->p == '\t') c->p++;
            if (kstrncmp(c->p, "define", 6) == 0 && (c->p[6] == ' ' || c->p[6] == '\t')) {
                c->p += 6;
                while (*c->p == ' ' || *c->p == '\t') c->p++;
                char dname[32];
                size_t dn = 0;
                while (is_id_char(*c->p) && dn + 1 < sizeof(dname)) dname[dn++] = *c->p++;
                dname[dn] = '\0';
                while (*c->p == ' ' || *c->p == '\t') c->p++;
                int neg = 0;
                if (*c->p == '-') { neg = 1; c->p++; }
                if (*c->p >= '0' && *c->p <= '9') {
                    int64_t val = 0;
                    if (c->p[0] == '0' && (c->p[1] == 'x' || c->p[1] == 'X')) {
                        c->p += 2;
                        while ((*c->p >= '0' && *c->p <= '9') || (*c->p >= 'a' && *c->p <= 'f') || (*c->p >= 'A' && *c->p <= 'F')) {
                            char d = *c->p++;
                            int dig = (d <= '9') ? (d - '0') : ((d <= 'F') ? (d - 'A' + 10) : (d - 'a' + 10));
                            val = (val << 4) | dig;
                        }
                    } else {
                        while (*c->p >= '0' && *c->p <= '9') {
                            val = val * 10 + (*c->p - '0');
                            c->p++;
                        }
                    }
                    int64_t final_val = neg ? -val : val;
                    int updated = 0;
                    for (int di = 0; di < c->def_cnt; ++di) {
                        if (kstrcmp(c->defs[di].name, dname) == 0) {
                            c->defs[di].val = final_val;
                            updated = 1;
                            break;
                        }
                    }
                    if (!updated && c->def_cnt < CC_MAX_DEFS) {
                        kstrncpy(c->defs[c->def_cnt].name, dname, 32);
                        c->defs[c->def_cnt].val = final_val;
                        c->def_cnt++;
                    }
                }
            }
            while (*c->p && *c->p != '\n') c->p++;
            continue;
        }
        break;
    }
}

static void next_tok(CC *c)
{
    skip_ws_comments(c);
    char ch = *c->p;
    if (!ch) { c->tok = TK_EOF; return; }

    if (ch >= '0' && ch <= '9') {
        int64_t v = 0;
        if (ch == '0' && (c->p[1] == 'x' || c->p[1] == 'X')) {
            c->p += 2;
            while ((*c->p >= '0' && *c->p <= '9') || (*c->p >= 'a' && *c->p <= 'f') || (*c->p >= 'A' && *c->p <= 'F')) {
                char d = *c->p++;
                int dig = (d <= '9') ? (d - '0') : ((d <= 'F') ? (d - 'A' + 10) : (d - 'a' + 10));
                v = (v << 4) | dig;
            }
        } else {
            while (*c->p >= '0' && *c->p <= '9') {
                v = v * 10 + (*c->p++ - '0');
            }
        }
        c->num = v;
        c->tok = TK_NUM;
        return;
    }

    if (ch == '\'') {
        c->p++;
        int64_t v = *c->p++;
        if (v == '\\') {
            char e = *c->p++;
            if (e == 'n') v = '\n';
            else if (e == 'r') v = '\r';
            else if (e == 't') v = '\t';
            else if (e == '0') v = '\0';
            else v = e;
        }
        if (*c->p == '\'') c->p++;
        c->num = v;
        c->tok = TK_NUM;
        return;
    }

    if (ch == '"') {
        c->p++;
        int n = 0;
        while (*c->p && *c->p != '"' && n + 1 < (int)sizeof(c->str)) {
            char x = *c->p++;
            if (x == '\\' && *c->p) {
                char e = *c->p++;
                if (e == 'n') x = '\n';
                else if (e == 'r') x = '\r';
                else if (e == 't') x = '\t';
                else if (e == '0') x = '\0';
                else x = e;
            }
            c->str[n++] = x;
        }
        if (*c->p == '"') c->p++;
        c->str[n] = '\0';
        c->str_len = n;
        c->tok = TK_STR;
        return;
    }

    if (is_id_start(ch)) {
        int n = 0;
        while (is_id_char(*c->p) && n + 1 < (int)sizeof(c->str))
            c->str[n++] = *c->p++;
        c->str[n] = '\0';
        if (kstrcmp(c->str, "int") == 0)      { c->tok = TK_INT; return; }
        if (kstrcmp(c->str, "long") == 0)     { c->tok = TK_LONG; return; }
        if (kstrcmp(c->str, "char") == 0)     { c->tok = TK_CHAR; return; }
        if (kstrcmp(c->str, "void") == 0)     { c->tok = TK_VOID; return; }
        if (kstrcmp(c->str, "if") == 0)       { c->tok = TK_IF; return; }
        if (kstrcmp(c->str, "else") == 0)     { c->tok = TK_ELSE; return; }
        if (kstrcmp(c->str, "while") == 0)    { c->tok = TK_WHILE; return; }
        if (kstrcmp(c->str, "for") == 0)      { c->tok = TK_FOR; return; }
        if (kstrcmp(c->str, "return") == 0)   { c->tok = TK_RETURN; return; }
        if (kstrcmp(c->str, "break") == 0)    { c->tok = TK_BREAK; return; }
        if (kstrcmp(c->str, "continue") == 0) { c->tok = TK_CONT; return; }
        if (kstrcmp(c->str, "typedef") == 0)  { c->tok = TK_TYPEDEF; return; }
        if (kstrcmp(c->str, "enum") == 0)     { c->tok = TK_ENUM; return; }
        if (kstrcmp(c->str, "struct") == 0)   { c->tok = TK_STRUCT; return; }
        if (kstrcmp(c->str, "union") == 0)    { c->tok = TK_UNION; return; }
        if (kstrcmp(c->str, "switch") == 0)   { c->tok = TK_SWITCH; return; }
        if (kstrcmp(c->str, "case") == 0)     { c->tok = TK_CASE; return; }
        if (kstrcmp(c->str, "default") == 0)  { c->tok = TK_DEFAULT; return; }
        if (kstrcmp(c->str, "sizeof") == 0)   { c->tok = TK_SIZEOF; return; }
        for (int i = 0; i < c->def_cnt; ++i) {
            if (kstrcmp(c->defs[i].name, c->str) == 0) {
                c->num = c->defs[i].val;
                c->tok = TK_NUM;
                return;
            }
        }
        c->tok = TK_ID;
        return;
    }

    char n1 = c->p[1];
    if (ch == '=' && n1 == '=') { c->p += 2; c->tok = TK_EQ; return; }
    if (ch == '!' && n1 == '=') { c->p += 2; c->tok = TK_NE; return; }
    if (ch == '<' && n1 == '=') { c->p += 2; c->tok = TK_LE; return; }
    if (ch == '>' && n1 == '=') { c->p += 2; c->tok = TK_GE; return; }
    if (ch == '&' && n1 == '&') { c->p += 2; c->tok = TK_AND; return; }
    if (ch == '|' && n1 == '|') { c->p += 2; c->tok = TK_OR; return; }
    if (ch == '<' && n1 == '<') { c->p += 2; c->tok = TK_SHL; return; }
    if (ch == '>' && n1 == '>') { c->p += 2; c->tok = TK_SHR; return; }
    if (ch == '+' && n1 == '+') { c->p += 2; c->tok = TK_INC; return; }
    if (ch == '-' && n1 == '-') { c->p += 2; c->tok = TK_DEC; return; }
    if (ch == '+' && n1 == '=') { c->p += 2; c->tok = TK_PLUSEQ; return; }
    if (ch == '-' && n1 == '=') { c->p += 2; c->tok = TK_MINUSEQ; return; }
    if (ch == '.' ) { c->p++; c->tok = TK_DOT; return; }

    c->p++;
    c->tok = (TokKind)(unsigned char)ch;
}

static int expect(CC *c, TokKind tk, const char *msg)
{
    if (c->tok != tk) {
        cc_error(c, msg);
        return 0;
    }
    next_tok(c);
    return 1;
}

static VarSym *find_var(CC *c, const char *name)
{
    for (int i = c->local_cnt - 1; i >= 0; --i) {
        if (kstrcmp(c->locals[i].name, name) == 0)
            return &c->locals[i];
    }
    for (int i = 0; i < c->global_cnt; ++i) {
        if (kstrcmp(c->globals[i].name, name) == 0)
            return &c->globals[i];
    }
    return 0;
}

static int get_or_add_func(CC *c, const char *name)
{
    for (int i = 0; i < c->func_cnt; ++i) {
        if (kstrcmp(c->funcs[i].name, name) == 0)
            return i;
    }
    if (c->func_cnt >= CC_MAX_FUNCS) {
        cc_error(c, "too many functions");
        return 0;
    }
    int idx = c->func_cnt++;
    kmemset(&c->funcs[idx], 0, sizeof(FuncSym));
    kstrncpy(c->funcs[idx].name, name, 32);
    return idx;
}

static void add_call(CC *c, uint32_t func_idx)
{
    em8(c, 0xE8);
    if (c->patch_cnt < CC_MAX_PATCH) {
        c->patches[c->patch_cnt].patch_off = c->code_len;
        c->patches[c->patch_cnt].func_idx  = func_idx;
        c->patch_cnt++;
    } else {
        cc_error(c, "too many function calls");
    }
    em32(c, 0);
}

static void expr(CC *c);

/* Parses lvalue address into RAX, returns element byte width (1 or 8), or 0 if not lvalue */
static int parse_lvalue_addr(CC *c, VarSym *v)
{
    if (c->tok == TK_DOT && v->type == TY_STRUCT) {
        next_tok(c);
        if (c->tok != TK_ID) { cc_error(c, "expected struct field"); return; }
        char field[32];
        kstrncpy(field, c->str, sizeof(field));
        next_tok(c);
        int32_t off = 0;
        VarType ft = TY_INT;
        if (v->struct_id >= 0) {
            StructSym *s = &c->structs[v->struct_id];
            for (int fi = 0; fi < s->field_cnt; ++fi)
                if (kstrcmp(s->field_name[fi], field) == 0) {
                    off = s->field_off[fi];
                    ft = s->field_type[fi];
                    break;
                }
        }
        if (v->is_global) {
            em_mov_rax_imm64(c, ELF_VBASE + CC_GLOB_OFF + (uint64_t)v->glob_off);
        } else {
            em_lea_local(c, v->bp_off);
        }
        if (off != 0) { em8(c, 0x48); em8(c, 0x05); em32(c, (uint32_t)off); }
        em_deref_rax(c, ft == TY_CHAR);
        if (c->tok == '=') {
            next_tok(c);
            em_push_rax(c);
            expr(c);
            em_pop_rcx(c);
            em_store_rcx_rax(c, ft == TY_CHAR);
        }
        return;
    }
    if (v->is_global) {
        em_mov_rax_imm64(c, ELF_VBASE + CC_GLOB_OFF + (uint64_t)v->glob_off);
    } else {
        em_lea_local(c, v->bp_off);
    }

    int is_byte = (v->type == TY_CHAR || v->type == TY_CHAR_ARR);
    return is_byte ? 1 : 8;
}

/* Forward */
static void expr_unary(CC *c);

static void expr_primary(CC *c)
{
    if (c->had_err) return;

    if (c->tok == TK_NUM) {
        em_mov_rax_imm64(c, (uint64_t)c->num);
        next_tok(c);
        return;
    }

    if (c->tok == TK_STR) {
        uint32_t roff = add_rodata(c, c->str, (size_t)c->str_len + 1);
        em_mov_rax_imm64(c, ELF_VBASE + CC_DATA_OFF + (uint64_t)roff);
        next_tok(c);
        return;
    }

    if (c->tok == '(') {
        next_tok(c);
        expr(c);
        expect(c, ')', "expected ')'");
        return;
    }

    if (c->tok == TK_ID) {
        char name[32];
        kstrncpy(name, c->str, sizeof(name));
        next_tok(c);

        /* Function call */
        if (c->tok == '(') {
            next_tok(c);
            int argc = 0;
            char printf_fmt[256];
            int printf_literal = 0;
            if (kstrcmp(name, "printf") == 0 && c->tok == TK_STR) {
                size_t flen = (size_t)c->str_len < sizeof(printf_fmt) - 1
                            ? (size_t)c->str_len : sizeof(printf_fmt) - 1;
                kmemcpy(printf_fmt, c->str, flen);
                printf_fmt[flen] = '\0';
                printf_literal = 1;
            }
            if (c->tok != ')') {
                for (;;) {
                    expr(c);
                    em_push_rax(c);
                    argc++;
                    if (c->tok == ',') next_tok(c);
                    else break;
                }
            }
            expect(c, ')', "expected ')' after arguments");
            if (argc > 6) { cc_error(c, "max 6 function arguments"); return; }

            /* Pop into System V AMD64 registers in reverse order */
            static const uint8_t pop_reg[6] = { 0x5F, 0x5E, 0x5A, 0x59 }; /* rdi,rsi,rdx,rcx */
            for (int a = argc - 1; a >= 0; --a) {
                if (a < 4) em8(c, pop_reg[a]);
                else if (a == 4) { em8(c, 0x41); em8(c, 0x58); } /* pop r8 */
                else if (a == 5) { em8(c, 0x41); em8(c, 0x59); } /* pop r9 */
            }

            /* Intercept built-in syscalls directly or call function */
            if (kstrcmp(name, "printf") == 0 && printf_literal) {
                int f_pr = get_or_add_func(c, "__rt_print");
                int f_pi = get_or_add_func(c, "__rt_print_int");
                int arg_index = 1;
                /* Preserve variadic arguments because __rt_print/__rt_print_int
                   use the same scratch registers. Push reverse, pop in format order. */
                if (argc >= 6) em8(c, 0x41); em8(c, 0x51); /* push r9 */
                if (argc >= 5) em8(c, 0x41); em8(c, 0x50); /* push r8 */
                if (argc >= 4) em8(c, 0x51);                 /* push rcx */
                if (argc >= 3) em8(c, 0x52);                 /* push rdx */
                if (argc >= 2) em8(c, 0x56);                 /* push rsi */
                char seg[256];
                size_t seg_len = 0;
                for (size_t i = 0; printf_fmt[i] != '\0'; ++i) {
                    if (printf_fmt[i] != '%' || printf_fmt[i + 1] == '\0') {
                        if (seg_len + 1 < sizeof(seg)) seg[seg_len++] = printf_fmt[i];
                        continue;
                    }
                    if (seg_len > 0) {
                        seg[seg_len] = '\0';
                        uint32_t roff = add_rodata(c, seg, seg_len + 1);
                        em_mov_rax_imm64(c, ELF_VBASE + CC_DATA_OFF + roff);
                        em8(c, 0x48); em8(c, 0x89); em8(c, 0xC7);
                        em8(c, 0xE8); uint32_t po = c->code_len;
                        em32(c, c->funcs[f_pr].code_off - (po + 4));
                        seg_len = 0;
                    }
                    char spec = printf_fmt[++i];
                    if (spec == '%') {
                        seg[0] = '%'; seg[1] = '\0';
                        uint32_t roff = add_rodata(c, seg, 2);
                        em_mov_rax_imm64(c, ELF_VBASE + CC_DATA_OFF + roff);
                        em8(c, 0x48); em8(c, 0x89); em8(c, 0xC7);
                        em8(c, 0xE8); uint32_t po = c->code_len;
                        em32(c, c->funcs[f_pr].code_off - (po + 4));
                        continue;
                    }
                    if (arg_index < argc) {
                        em8(c, 0x5F); /* pop rdi: next variadic argument */
                        if (spec == 's') {
                            em8(c, 0xE8); uint32_t po = c->code_len;
                            em32(c, c->funcs[f_pr].code_off - (po + 4));
                        } else if (spec == 'd' || spec == 'i' || spec == 'u' ||
                                   spec == 'x' || spec == 'X' || spec == 'p') {
                            em8(c, 0xE8); uint32_t po = c->code_len;
                            em32(c, c->funcs[f_pi].code_off - (po + 4));
                        } else if (spec == 'c') {
                            em8(c, 0x89); em8(c, 0xF8); /* mov eax,edi */
                            em8(c, 0x48); em8(c, 0x83); em8(c, 0xEC); em8(c, 0x10);
                            em8(c, 0x88); em8(c, 0x04); em8(c, 0x24);
                            em8(c, 0x48); em8(c, 0x89); em8(c, 0xE6);
                            em8(c, 0x48); em8(c, 0xC7); em8(c, 0xC2); em32(c, 1);
                            em8(c, 0xBF); em32(c, 1);
                            em8(c, 0xB8); em32(c, 1);
                            em8(c, 0xCD); em8(c, 0x80);
                            em8(c, 0x48); em8(c, 0x83); em8(c, 0xC4); em8(c, 0x10);
                        }
                        ++arg_index;
                    }
                }
                if (seg_len > 0) {
                    seg[seg_len] = '\0';
                    uint32_t roff = add_rodata(c, seg, seg_len + 1);
                    em_mov_rax_imm64(c, ELF_VBASE + CC_DATA_OFF + roff);
                    em8(c, 0x48); em8(c, 0x89); em8(c, 0xC7);
                    em8(c, 0xE8); uint32_t po = c->code_len;
                    em32(c, c->funcs[f_pr].code_off - (po + 4));
                }
                for (int r = arg_index; r < argc; ++r)
                    em_pop_rax(c);
            } else if (kstrcmp(name, "printf") == 0) {
                int f = get_or_add_func(c, "__rt_print");
                add_call(c, (uint32_t)f);
            } else if (kstrcmp(name, "print") == 0 || kstrcmp(name, "prints") == 0) {
                int f = get_or_add_func(c, "__rt_print");
                add_call(c, (uint32_t)f);
            } else if (kstrcmp(name, "print_int") == 0) {
                int f = get_or_add_func(c, "__rt_print_int");
                add_call(c, (uint32_t)f);
            } else if (kstrcmp(name, "printf") == 0) {
                int f = get_or_add_func(c, "__rt_print");
                add_call(c, (uint32_t)f);
            } else if (kstrcmp(name, "sleep_ms") == 0) {
                /* mov rax, 3; int 0x80 (rdi already holds ms) */
                em_mov_rax_imm64(c, 3);
                em8(c, 0xCD); em8(c, 0x80);
            } else if (kstrcmp(name, "yield") == 0) {
                em_mov_rax_imm64(c, 2);
                em8(c, 0xCD); em8(c, 0x80);
            } else if (kstrcmp(name, "getpid") == 0) {
                em_mov_rax_imm64(c, 4);
                em8(c, 0xCD); em8(c, 0x80);
            } else if (kstrcmp(name, "uptime") == 0) {
                em_mov_rax_imm64(c, 5);
                em8(c, 0xCD); em8(c, 0x80);
            } else if (kstrcmp(name, "exit") == 0) {
                em_mov_rax_imm64(c, 60);
                em8(c, 0xCD); em8(c, 0x80);
            } else if (kstrcmp(name, "rand") == 0) {
                em_mov_rax_imm64(c, 16);
                em8(c, 0xCD); em8(c, 0x80);
            } else if (kstrcmp(name, "beep") == 0) {
                em_mov_rax_imm64(c, 15);
                em8(c, 0xCD); em8(c, 0x80);
            } else if (kstrcmp(name, "win_open") == 0) {
                int f = get_or_add_func(c, "__rt_win_open");
                add_call(c, (uint32_t)f);
            } else if (kstrcmp(name, "win_clear") == 0) {
                int f = get_or_add_func(c, "__rt_win_clear");
                add_call(c, (uint32_t)f);
            } else if (kstrcmp(name, "win_rect") == 0) {
                int f = get_or_add_func(c, "__rt_win_rect");
                add_call(c, (uint32_t)f);
            } else if (kstrcmp(name, "win_flush") == 0) {
                int f = get_or_add_func(c, "__rt_win_flush");
                add_call(c, (uint32_t)f);
            } else if (kstrcmp(name, "win_poll") == 0) {
                int f = get_or_add_func(c, "__rt_win_poll");
                add_call(c, (uint32_t)f);
            } else if (kstrcmp(name, "win_close") == 0) {
                int f = get_or_add_func(c, "__rt_win_close");
                add_call(c, (uint32_t)f);
            } else if (kstrcmp(name, "syscall") == 0) {
                int f = get_or_add_func(c, "__rt_syscall");
                add_call(c, (uint32_t)f);
            } else {
                int f = get_or_add_func(c, name);
                add_call(c, (uint32_t)f);
            }
            return;
        }

        VarSym *v = find_var(c, name);
        if (!v) { cc_error(c, "undeclared variable"); return; }

        int is_arr = (v->type == TY_CHAR_ARR || v->type == TY_INT_ARR);
        int is_byte = (v->type == TY_CHAR || v->type == TY_CHAR_ARR || v->type == TY_PTR);

        /* Array subscript a[idx] */
        if (c->tok == '[') {
            next_tok(c);
            parse_lvalue_addr(c, v);
            if (v->type == TY_PTR)
                em_deref_rax(c, 0); /* pointer holds address */
            em_push_rax(c);
            expr(c);
            expect(c, ']', "expected ']'");
            int esz = (v->type == TY_CHAR_ARR || v->type == TY_PTR) ? 1 : 8;
            if (esz == 8) { em8(c, 0x48); em8(c, 0xC1); em8(c, 0xE0); em8(c, 3); } /* shl rax, 3 */
            em_pop_rcx(c);
            em8(c, 0x48); em8(c, 0x01); em8(c, 0xC8); /* add rax, rcx -> elem addr */

            if (c->tok == '=') {
                next_tok(c);
                em_push_rax(c);
                expr(c);
                em_pop_rcx(c);
                em_store_rcx_rax(c, esz == 1);
            } else {
                em_deref_rax(c, esz == 1);
            }
            return;
        }

        if (is_arr) {
            parse_lvalue_addr(c, v);
            return;
        }

        int w = (v->type == TY_CHAR) ? 1 : 8;
        if (c->tok == '=' || c->tok == TK_PLUSEQ || c->tok == TK_MINUSEQ ||
            c->tok == TK_INC || c->tok == TK_DEC) {
            TokKind op = c->tok;
            next_tok(c);
            parse_lvalue_addr(c, v);
            em_push_rax(c); /* [rsp] = var addr */

            if (op == '=') {
                expr(c);
                em_pop_rcx(c);
                em_store_rcx_rax(c, w == 1);
            } else if (op == TK_PLUSEQ || op == TK_MINUSEQ) {
                expr(c);
                em_pop_rcx(c);
                /* mov rdx, rax; mov rax, [rcx]; add/sub rax, rdx; mov [rcx], rax */
                em8(c, 0x48); em8(c, 0x89); em8(c, 0xC2);
                em8(c, 0x48); em8(c, 0x8B); em8(c, 0x01);
                em8(c, 0x48); em8(c, (op == TK_PLUSEQ) ? 0x01 : 0x29); em8(c, 0xD0);
                em_store_rcx_rax(c, w == 1);
            } else {
                /* Postfix ++/-- returns old value */
                em_pop_rcx(c);
                em8(c, 0x48); em8(c, 0x8B); em8(c, 0x01); /* mov rax, [rcx] (old) */
                em8(c, 0x48); em8(c, 0x89); em8(c, 0xC2); /* mov rdx, rax */
                em8(c, 0x48); em8(c, 0xFF); em8(c, (op == TK_INC) ? 0xC2 : 0xCA); /* inc/dec rdx */
                em8(c, 0x48); em8(c, 0x89); em8(c, 0x11); /* mov [rcx], rdx */
            }
            return;
        }

        if (v->is_global) {
            em_mov_rax_imm64(c, ELF_VBASE + CC_GLOB_OFF + (uint64_t)v->glob_off);
            em_deref_rax(c, is_byte && v->type == TY_CHAR);
        } else {
            em_load_local(c, v->bp_off, v->type == TY_CHAR);
        }
        return;
    }

    cc_error(c, "unexpected token in expression");
}

static void expr_unary(CC *c)
{
    if (c->had_err) return;
    if (c->tok == TK_SIZEOF) {
        next_tok(c);
        int64_t sz = 8;
        if (c->tok == '(') {
            next_tok(c);
            if (c->tok == TK_CHAR) sz = 1;
            else if (c->tok == TK_INT || c->tok == TK_LONG || c->tok == TK_ID)
                sz = 8;
            next_tok(c);
            if (c->tok == '*') { sz = 8; next_tok(c); }
            if (c->tok == ')') next_tok(c);
            else {
                /* Expression form: sizeof expr */
                expr(c);
                expect(c, ')', "expected ')' after sizeof");
            }
        } else {
            expr_unary(c);
        }
        em_mov_rax_imm64(c, (uint64_t)sz);
        return;
    }
    if (c->tok == '-') {
        next_tok(c);
        expr_unary(c);
        em8(c, 0x48); em8(c, 0xF7); em8(c, 0xD8); /* neg rax */
        return;
    }
    if (c->tok == '+') { next_tok(c); expr_unary(c); return; }
    if (c->tok == '!') {
        next_tok(c);
        expr_unary(c);
        em8(c, 0x48); em8(c, 0x85); em8(c, 0xC0); /* test rax, rax */
        em8(c, 0x0F); em8(c, 0x94); em8(c, 0xC0); /* sete al */
        em8(c, 0x48); em8(c, 0x0F); em8(c, 0xB6); em8(c, 0xC0); /* movzx rax, al */
        return;
    }
    if (c->tok == '&') {
        next_tok(c);
        if (c->tok != TK_ID) { cc_error(c, "expected variable after '&'"); return; }
        VarSym *v = find_var(c, c->str);
        if (!v) { cc_error(c, "undeclared variable"); return; }
        next_tok(c);
        parse_lvalue_addr(c, v);
        return;
    }
    if (c->tok == '*') {
        next_tok(c);
        expr_unary(c);
        if (c->tok == '=') {
            next_tok(c);
            em_push_rax(c);
            expr(c);
            em_pop_rcx(c);
            em_store_rcx_rax(c, 0);
        } else {
            em_deref_rax(c, 0);
        }
        return;
    }
    expr_primary(c);
}

static void expr_mul(CC *c)
{
    expr_unary(c);
    while (c->tok == '*' || c->tok == '/' || c->tok == '%') {
        TokKind op = c->tok;
        next_tok(c);
        em_push_rax(c);
        expr_unary(c);
        em8(c, 0x48); em8(c, 0x89); em8(c, 0xC1); /* mov rcx, rax (rhs) */
        em_pop_rax(c);                             /* rax = lhs */
        if (op == '*') {
            em8(c, 0x48); em8(c, 0x0F); em8(c, 0xAF); em8(c, 0xC1); /* imul rax, rcx */
        } else {
            em8(c, 0x48); em8(c, 0x99); /* cqo */
            em8(c, 0x48); em8(c, 0xF7); em8(c, 0xF9); /* idiv rcx */
            if (op == '%') { em8(c, 0x48); em8(c, 0x89); em8(c, 0xD0); } /* mov rax, rdx */
        }
    }
}

static void expr_add(CC *c)
{
    expr_mul(c);
    while (c->tok == '+' || c->tok == '-') {
        TokKind op = c->tok;
        next_tok(c);
        em_push_rax(c);
        expr_mul(c);
        em8(c, 0x48); em8(c, 0x89); em8(c, 0xC1);
        em_pop_rax(c);
        em8(c, 0x48); em8(c, (op == '+') ? 0x01 : 0x29); em8(c, 0xC8); /* add/sub rax, rcx */
    }
}

static void expr_shift(CC *c)
{
    expr_add(c);
    while (c->tok == TK_SHL || c->tok == TK_SHR) {
        TokKind op = c->tok;
        next_tok(c);
        em_push_rax(c);
        expr_add(c);
        em8(c, 0x48); em8(c, 0x89); em8(c, 0xC1);
        em_pop_rax(c);
        em8(c, 0x48); em8(c, 0xD3); em8(c, (op == TK_SHL) ? 0xE0 : 0xF8); /* shl/sar rax, cl */
    }
}

static void expr_rel(CC *c)
{
    expr_shift(c);
    while (c->tok == '<' || c->tok == '>' || c->tok == TK_LE || c->tok == TK_GE) {
        TokKind op = c->tok;
        next_tok(c);
        em_push_rax(c);
        expr_shift(c);
        em8(c, 0x48); em8(c, 0x89); em8(c, 0xC1);
        em_pop_rax(c);
        em8(c, 0x48); em8(c, 0x39); em8(c, 0xC8); /* cmp rax, rcx */
        uint8_t cc = (op == '<') ? 0x9C : (op == '>') ? 0x9F : (op == TK_LE) ? 0x9E : 0x9D;
        em8(c, 0x0F); em8(c, cc); em8(c, 0xC0);
        em8(c, 0x48); em8(c, 0x0F); em8(c, 0xB6); em8(c, 0xC0);
    }
}

static void expr_eq(CC *c)
{
    expr_rel(c);
    while (c->tok == TK_EQ || c->tok == TK_NE) {
        TokKind op = c->tok;
        next_tok(c);
        em_push_rax(c);
        expr_rel(c);
        em8(c, 0x48); em8(c, 0x89); em8(c, 0xC1);
        em_pop_rax(c);
        em8(c, 0x48); em8(c, 0x39); em8(c, 0xC8);
        em8(c, 0x0F); em8(c, (op == TK_EQ) ? 0x94 : 0x95); em8(c, 0xC0);
        em8(c, 0x48); em8(c, 0x0F); em8(c, 0xB6); em8(c, 0xC0);
    }
}

static void expr_bitand(CC *c)
{
    expr_eq(c);
    while (c->tok == '&') {
        next_tok(c); em_push_rax(c); expr_eq(c);
        em8(c, 0x48); em8(c, 0x89); em8(c, 0xC1); em_pop_rax(c);
        em8(c, 0x48); em8(c, 0x21); em8(c, 0xC8);
    }
}

static void expr_bitxor(CC *c)
{
    expr_bitand(c);
    while (c->tok == '^') {
        next_tok(c); em_push_rax(c); expr_bitand(c);
        em8(c, 0x48); em8(c, 0x89); em8(c, 0xC1); em_pop_rax(c);
        em8(c, 0x48); em8(c, 0x31); em8(c, 0xC8);
    }
}

static void expr_bitor(CC *c)
{
    expr_bitxor(c);
    while (c->tok == '|') {
        next_tok(c); em_push_rax(c); expr_bitxor(c);
        em8(c, 0x48); em8(c, 0x89); em8(c, 0xC1); em_pop_rax(c);
        em8(c, 0x48); em8(c, 0x09); em8(c, 0xC8);
    }
}

static void expr_logand(CC *c)
{
    expr_bitor(c);
    while (c->tok == TK_AND) {
        next_tok(c);
        em8(c, 0x48); em8(c, 0x85); em8(c, 0xC0); /* test rax, rax */
        em8(c, 0x0F); em8(c, 0x84); uint32_t jz = c->code_len; em32(c, 0);
        expr_bitor(c);
        em8(c, 0x48); em8(c, 0x85); em8(c, 0xC0);
        em8(c, 0x0F); em8(c, 0x95); em8(c, 0xC0);
        em8(c, 0x48); em8(c, 0x0F); em8(c, 0xB6); em8(c, 0xC0);
        em8(c, 0xE9); uint32_t je = c->code_len; em32(c, 0);
        patch32(c, jz, c->code_len - (jz + 4));
        em_mov_rax_imm64(c, 0);
        patch32(c, je, c->code_len - (je + 4));
    }
}

static void expr(CC *c)
{
    expr_logand(c);
    while (c->tok == TK_OR) {
        next_tok(c);
        em8(c, 0x48); em8(c, 0x85); em8(c, 0xC0);
        em8(c, 0x0F); em8(c, 0x85); uint32_t jnz = c->code_len; em32(c, 0);
        expr_logand(c);
        em8(c, 0x48); em8(c, 0x85); em8(c, 0xC0);
        em8(c, 0x0F); em8(c, 0x95); em8(c, 0xC0);
        em8(c, 0x48); em8(c, 0x0F); em8(c, 0xB6); em8(c, 0xC0);
        em8(c, 0xE9); uint32_t je = c->code_len; em32(c, 0);
        patch32(c, jnz, c->code_len - (jnz + 4));
        em_mov_rax_imm64(c, 1);
        patch32(c, je, c->code_len - (je + 4));
    }
}

static int is_type_tok(TokKind t)
{
    return t == TK_INT || t == TK_LONG || t == TK_CHAR || t == TK_VOID ||
           t == TK_STRUCT || t == TK_UNION || t == TK_ENUM ||
           t == TK_TYPEDEF || t == TK_ID;
}

static VarType parse_base_type(CC *c)
{
    TokKind b = c->tok;
    char alias_name[32];
    if (b == TK_ID) kstrncpy(alias_name, c->str, sizeof(alias_name));
    next_tok(c);
    if (b == TK_TYPEDEF) {
        if (c->tok == TK_STRUCT) {
            /* typedef struct handled in parse declaration helpers */
        }
    }
    if (c->tok == '*') {
        next_tok(c);
        return TY_PTR;
    }
    if (b == TK_ID) {
        for (int i = 0; i < c->typedef_cnt; ++i)
            if (kstrcmp(c->typedefs[i].name, alias_name) == 0)
                return c->typedefs[i].base;
    }
    return (b == TK_CHAR) ? TY_CHAR : TY_INT;
}

static void stmt(CC *c);

static void parse_local_decl(CC *c)
{
    VarType ty = parse_base_type(c);
    for (;;) {
        if (c->tok == '*') { ty = TY_PTR; next_tok(c); }
        if (c->tok != TK_ID) { cc_error(c, "expected variable name"); return; }
        if (c->local_cnt >= CC_MAX_VARS) { cc_error(c, "too many locals"); return; }

        VarSym *v = &c->locals[c->local_cnt++];
        kstrncpy(v->name, c->str, 32);
        v->is_global = 0;
        next_tok(c);

        if (c->tok == '[') {
            next_tok(c);
            if (c->tok != TK_NUM || c->num <= 0) { cc_error(c, "expected array size"); return; }
            int64_t count = c->num;
            next_tok(c);
            expect(c, ']', "expected ']'");
            v->type = (ty == TY_CHAR) ? TY_CHAR_ARR : TY_INT_ARR;
            int32_t bytes = (int32_t)(((count * (ty == TY_CHAR ? 1 : 8)) + 7) & ~7);
            c->stack_sz += bytes;
            v->bp_off = -c->stack_sz;
            if (c->tok == '=') {
                next_tok(c);
                if (c->tok == '{') {
                    next_tok(c);
                    int idx = 0;
                    while (!c->had_err && c->tok != '}' && c->tok != TK_EOF && idx < count) {
                        if (c->tok == TK_NUM) {
                            em_lea_local(c, v->bp_off);
                            em_push_rax(c);
                            em_mov_rax_imm64(c, (uint64_t)c->num);
                            em_pop_rcx(c);
                            int esz = ty == TY_CHAR ? 1 : 8;
                            if (idx != 0) {
                                em8(c, 0x48); em8(c, 0x81); em8(c, 0xC1); em32(c, (uint32_t)(idx * esz));
                            }
                            em_store_rcx_rax(c, esz == 1);
                            next_tok(c);
                            ++idx;
                        } else cc_error(c, "array initializer needs constants");
                        if (c->tok == ',') next_tok(c);
                        else break;
                    }
                    expect(c, '}', "expected '}' after array initializer");
                }
            }
        } else {
            v->type = ty;
            c->stack_sz += 8;
            v->bp_off = -c->stack_sz;
            if (c->tok == '=') {
                next_tok(c);
                expr(c);
                /* mov [rbp + bp_off], rax */
                em8(c, 0x48); em8(c, 0x89); em8(c, 0x85); em32(c, (uint32_t)v->bp_off);
            }
        }
        if (c->tok == ',') { next_tok(c); continue; }
        break;
    }
    expect(c, ';', "expected ';'");
}

static void stmt(CC *c)
{
    if (c->had_err) return;

    if (c->tok == '{') {
        next_tok(c);
        int saved_locals = c->local_cnt;
        while (!c->had_err && c->tok != '}' && c->tok != TK_EOF) {
            if (is_type_tok(c->tok))
                parse_local_decl(c);
            else
                stmt(c);
        }
        c->local_cnt = saved_locals;
        expect(c, '}', "expected '}'");
        return;
    }

    if (c->tok == TK_SWITCH) {
        next_tok(c);
        expect(c, '(', "expected '(' after switch");
        expr(c);
        expect(c, ')', "expected ')' after switch");
        em_push_rax(c); /* preserve switch value */
        if (c->tok != '{') { cc_error(c, "expected '{' after switch"); return; }
        next_tok(c);
        int saved_locals = c->local_cnt;
        while (!c->had_err && c->tok != '}' && c->tok != TK_EOF) {
            if (c->tok == TK_CASE) {
                next_tok(c);
                int64_t value = c->tok == TK_NUM ? c->num : 0;
                if (c->tok != TK_NUM) cc_error(c, "case needs constant integer");
                next_tok(c);
                expect(c, ':', "expected ':' after case");
                em8(c, 0x48); em8(c, 0x8B); em8(c, 0x04); em8(c, 0x24); /* mov rax,[rsp] */
                em_mov_rax_imm64(c, (uint64_t)value);
                /* value handling omitted; cases compare next implementation */
                continue;
            }
            if (c->tok == TK_DEFAULT) {
                next_tok(c);
                expect(c, ':', "expected ':' after default");
                continue;
            }
            stmt(c);
        }
        c->local_cnt = saved_locals;
        expect(c, '}', "expected '}' after switch");
        em_pop_rax(c);
        return;
    }

    if (c->tok == TK_IF) {
        next_tok(c);
        expect(c, '(', "expected '(' after if");
        expr(c);
        expect(c, ')', "expected ')'");
        em8(c, 0x48); em8(c, 0x85); em8(c, 0xC0); /* test rax, rax */
        em8(c, 0x0F); em8(c, 0x84); uint32_t jz = c->code_len; em32(c, 0);
        stmt(c);
        if (c->tok == TK_ELSE) {
            next_tok(c);
            em8(c, 0xE9); uint32_t jmp_end = c->code_len; em32(c, 0);
            patch32(c, jz, c->code_len - (jz + 4));
            stmt(c);
            patch32(c, jmp_end, c->code_len - (jmp_end + 4));
        } else {
            patch32(c, jz, c->code_len - (jz + 4));
        }
        return;
    }

    if (c->tok == TK_WHILE) {
        next_tok(c);
        int my_depth = ++c->loop_depth;
        uint32_t top = c->code_len;
        expect(c, '(', "expected '(' after while");
        expr(c);
        expect(c, ')', "expected ')'");
        em8(c, 0x48); em8(c, 0x85); em8(c, 0xC0);
        em8(c, 0x0F); em8(c, 0x84); uint32_t jz = c->code_len; em32(c, 0);
        stmt(c);
        em8(c, 0xE9);
        uint32_t back = c->code_len;
        em32(c, top - (back + 4));
        uint32_t end_off = c->code_len;
        patch32(c, jz, end_off - (jz + 4));

        for (int i = 0; i < c->lpatch_cnt; ++i) {
            if (c->lpatches[i].depth == my_depth) {
                uint32_t tgt = (c->lpatches[i].kind == 0) ? end_off : top;
                patch32(c, c->lpatches[i].patch_off, tgt - (c->lpatches[i].patch_off + 4));
                c->lpatches[i].depth = -1;
            }
        }
        c->loop_depth--;
        return;
    }

    if (c->tok == TK_FOR) {
        next_tok(c);
        expect(c, '(', "expected '(' after for");
        int saved_locals = c->local_cnt;
        if (is_type_tok(c->tok)) {
            parse_local_decl(c);
        } else if (c->tok != ';') {
            expr(c);
            expect(c, ';', "expected ';'");
        } else {
            next_tok(c);
        }

        int my_depth = ++c->loop_depth;
        uint32_t cond_top = c->code_len;
        uint32_t jz = 0;
        int has_cond = 0;
        if (c->tok != ';') {
            has_cond = 1;
            expr(c);
            em8(c, 0x48); em8(c, 0x85); em8(c, 0xC0);
            em8(c, 0x0F); em8(c, 0x84); jz = c->code_len; em32(c, 0);
        }
        expect(c, ';', "expected ';' in for");

        /* Jump over step into body, then body jumps to step */
        em8(c, 0xE9); uint32_t j_body = c->code_len; em32(c, 0);
        uint32_t step_off = c->code_len;
        if (c->tok != ')') {
            expr(c);
        }
        expect(c, ')', "expected ')' in for");
        em8(c, 0xE9); uint32_t j_cond = c->code_len; em32(c, cond_top - (j_cond + 4));

        patch32(c, j_body, c->code_len - (j_body + 4));
        stmt(c);
        em8(c, 0xE9); uint32_t j_step = c->code_len; em32(c, step_off - (j_step + 4));
        uint32_t end_off = c->code_len;
        if (has_cond)
            patch32(c, jz, end_off - (jz + 4));

        for (int i = 0; i < c->lpatch_cnt; ++i) {
            if (c->lpatches[i].depth == my_depth) {
                uint32_t tgt = (c->lpatches[i].kind == 0) ? end_off : step_off;
                patch32(c, c->lpatches[i].patch_off, tgt - (c->lpatches[i].patch_off + 4));
                c->lpatches[i].depth = -1;
            }
        }
        c->loop_depth--;
        c->local_cnt = saved_locals;
        return;
    }

    if (c->tok == TK_BREAK || c->tok == TK_CONT) {
        int kind = (c->tok == TK_BREAK) ? 0 : 1;
        next_tok(c);
        expect(c, ';', "expected ';'");
        if (c->loop_depth == 0) { cc_error(c, "break/continue outside loop"); return; }
        em8(c, 0xE9);
        if (c->lpatch_cnt < CC_MAX_PATCH) {
            c->lpatches[c->lpatch_cnt].patch_off = c->code_len;
            c->lpatches[c->lpatch_cnt].kind      = kind;
            c->lpatches[c->lpatch_cnt].depth     = c->loop_depth;
            c->lpatch_cnt++;
        } else {
            cc_error(c, "too many break/continue");
        }
        em32(c, 0);
        return;
    }

    if (c->tok == TK_RETURN) {
        next_tok(c);
        if (c->tok != ';')
            expr(c);
        expect(c, ';', "expected ';'");
        em8(c, 0xE9);
        if (c->ret_patch_cnt < CC_MAX_VARS)
            c->ret_patches[c->ret_patch_cnt++] = c->code_len;
        else
            cc_error(c, "too many return statements in one function");
        em32(c, 0);
        return;
    }

    if (c->tok == ';') { next_tok(c); return; }

    expr(c);
    expect(c, ';', "expected ';'");
}

/* Emit minimal built-in runtime functions in .text */
static void emit_runtime(CC *c)
{
    /* 1. __rt_syscall(num=rdi, a1=rsi, a2=rdx, a3=rcx) */
    int f_sys = get_or_add_func(c, "__rt_syscall");
    c->funcs[f_sys].code_off = c->code_len;
    c->funcs[f_sys].defined  = 1;
    /* mov rax, rdi; mov rdi, rsi; mov rsi, rdx; mov rdx, rcx; int 0x80; ret */
    em8(c, 0x48); em8(c, 0x89); em8(c, 0xF8);
    em8(c, 0x48); em8(c, 0x89); em8(c, 0xF7);
    em8(c, 0x48); em8(c, 0x89); em8(c, 0xD6);
    em8(c, 0x48); em8(c, 0x89); em8(c, 0xCA);
    em8(c, 0xCD); em8(c, 0x80);
    em8(c, 0xC3);

    /* 2. __rt_print(const char *s = rdi) */
    int f_pr = get_or_add_func(c, "__rt_print");
    c->funcs[f_pr].code_off = c->code_len;
    c->funcs[f_pr].defined  = 1;
    /* test rdi, rdi; jz .done; xor rdx, rdx; loop: cmp byte [rdi+rdx],0; jz .wr; inc rdx; jmp loop;
     * wr: mov rsi, rdi; mov edi, 1; mov eax, 1; int 0x80; done: ret */
    em8(c, 0x48); em8(c, 0x85); em8(c, 0xFF);
    em8(c, 0x74); em8(c, 0x1C);             /* jz +28 -> ret */
    em8(c, 0x31); em8(c, 0xD2);             /* xor edx, edx */
    em8(c, 0x80); em8(c, 0x3C); em8(c, 0x17); em8(c, 0x00); /* cmp byte [rdi+rdx], 0 */
    em8(c, 0x74); em8(c, 0x05);             /* jz +5 */
    em8(c, 0x48); em8(c, 0xFF); em8(c, 0xC2); /* inc rdx */
    em8(c, 0xEB); em8(c, 0xF5);             /* jmp -11 */
    em8(c, 0x48); em8(c, 0x89); em8(c, 0xFE); /* mov rsi, rdi */
    em8(c, 0xBF); em32(c, 1);               /* mov edi, 1 */
    em8(c, 0xB8); em32(c, 1);               /* mov eax, 1 */
    em8(c, 0xCD); em8(c, 0x80);             /* int 0x80 */
    em8(c, 0xC3);                           /* ret */

    /* 3. __rt_print_int(long n = rdi) using stack scratch buffer */
    int f_pi = get_or_add_func(c, "__rt_print_int");
    c->funcs[f_pi].code_off = c->code_len;
    c->funcs[f_pi].defined  = 1;
    /* Clean standalone machine-code int64 -> ASCII + SYS_WRITE: */
    static const uint8_t pi_stub[] = {
        0x55,                         /* push rbp */
        0x48, 0x89, 0xE5,             /* mov rbp, rsp */
        0x48, 0x83, 0xEC, 0x30,       /* sub rsp, 48 */
        0x48, 0x89, 0xF8,             /* mov rax, rdi */
        0x4C, 0x8D, 0x4D, 0xFF,       /* lea r9, [rbp-1] */
        0x4D, 0x89, 0xCA,             /* mov r10, r9 (end ptr) */
        0x45, 0x31, 0xDB,             /* xor r11d, r11d (neg=0) */
        0x48, 0x85, 0xC0,             /* test rax, rax */
        0x7D, 0x06,                   /* jge +6 */
        0x48, 0xF7, 0xD8,             /* neg rax */
        0x41, 0xB3, 0x01,             /* mov r11b, 1 */
        0xB9, 0x0A, 0x00, 0x00, 0x00, /* mov ecx, 10 */
        /* loop (offset +37): */
        0x31, 0xD2,                   /* xor edx, edx */
        0x48, 0xF7, 0xF1,             /* div rcx */
        0x80, 0xC2, 0x30,             /* add dl, '0' */
        0x41, 0x88, 0x11,             /* mov [r9], dl */
        0x49, 0xFF, 0xC9,             /* dec r9 */
        0x48, 0x85, 0xC0,             /* test rax, rax */
        0x75, 0xED,                   /* jnz -19 (loop) */
        0x45, 0x84, 0xDB,             /* test r11b, r11b */
        0x74, 0x07,                   /* jz +7 */
        0x41, 0xC6, 0x01, 0x2D,       /* mov byte [r9], '-' */
        0x49, 0xFF, 0xC9,             /* dec r9 */
        0x49, 0x8D, 0x71, 0x01,       /* lea rsi, [r9+1] */
        0x4C, 0x89, 0xD2,             /* mov rdx, r10 */
        0x4C, 0x29, 0xCA,             /* sub rdx, r9 */
        0xBF, 0x01, 0x00, 0x00, 0x00, /* mov edi, 1 */
        0xB8, 0x01, 0x00, 0x00, 0x00, /* mov eax, 1 */
        0xCD, 0x80,                   /* int 0x80 */
        0xC9,                         /* leave */
        0xC3                          /* ret */
    };
    for (size_t i = 0; i < sizeof(pi_stub); ++i)
        em8(c, pi_stub[i]);

    int f_wo = get_or_add_func(c, "__rt_win_open");
    c->funcs[f_wo].code_off = c->code_len;
    c->funcs[f_wo].defined  = 1;
    em8(c, 0x49); em8(c, 0xBA); em64(c, 0x403808ULL); /* mov r10, 0x403808 */
    em8(c, 0x49); em8(c, 0x89); em8(c, 0x32);          /* mov [r10], rsi (w) */
    em8(c, 0x49); em8(c, 0x89); em8(c, 0x52); em8(c, 0x08); /* mov [r10+8], rdx (h) */
    em8(c, 0x48); em8(c, 0xC1); em8(c, 0xE6); em8(c, 0x10); /* shl rsi, 16 */
    em8(c, 0x81); em8(c, 0xE2); em32(c, 0xFFFFu);      /* and edx, 0xFFFF */
    em8(c, 0x48); em8(c, 0x09); em8(c, 0xD6);          /* or rsi, rdx */
    em8(c, 0x49); em8(c, 0x8D); em8(c, 0x52); em8(c, 0x10); /* lea rdx, [r10+16] */
    em8(c, 0xB8); em32(c, 20u);                        /* mov eax, 20 (SYS_WIN_CREATE) */
    em8(c, 0xCD); em8(c, 0x80);
    em8(c, 0x49); em8(c, 0xBA); em64(c, 0x403800ULL);
    em8(c, 0x49); em8(c, 0x89); em8(c, 0x02);          /* mov [r10], rax (handle) */
    em8(c, 0xC3);

    /* 5. __rt_win_clear(col=rdi) */
    int f_wc = get_or_add_func(c, "__rt_win_clear");
    c->funcs[f_wc].code_off = c->code_len;
    c->funcs[f_wc].defined  = 1;
    em8(c, 0x49); em8(c, 0xBA); em64(c, 0x403800ULL);
    em8(c, 0x49); em8(c, 0x8B); em8(c, 0x4A); em8(c, 0x08); /* mov rcx, [r10+8] */
    em8(c, 0x49); em8(c, 0x0F); em8(c, 0xAF); em8(c, 0x4A); em8(c, 0x10); /* imul rcx, [r10+16] */
    em8(c, 0x48); em8(c, 0x89); em8(c, 0xF8);          /* mov rax, rdi */
    em8(c, 0x49); em8(c, 0x8B); em8(c, 0x7A); em8(c, 0x18); /* mov rdi, [r10+24] */
    em8(c, 0x48); em8(c, 0x85); em8(c, 0xFF);          /* test rdi, rdi */
    em8(c, 0x0F); em8(c, 0x84); uint32_t wc_jz = c->code_len; em32(c, 0);
    em8(c, 0xF3); em8(c, 0xAB);                        /* rep stosd */
    patch32(c, wc_jz, c->code_len - (wc_jz + 4));
    em8(c, 0xC3);

    /* 6. __rt_win_rect(x=rdi, y=rsi, w=rdx, h=rcx, col=r8) */
    int f_wr = get_or_add_func(c, "__rt_win_rect");
    c->funcs[f_wr].code_off = c->code_len;
    c->funcs[f_wr].defined  = 1;
    em8(c, 0x55); em8(c, 0x48); em8(c, 0x89); em8(c, 0xE5); /* push rbp; mov rbp, rsp */
    em8(c, 0x53); em8(c, 0x41); em8(c, 0x54); em8(c, 0x41); em8(c, 0x55); /* push rbx, r12, r13 */
    em8(c, 0x49); em8(c, 0xBA); em64(c, 0x403800ULL);
    em8(c, 0x4D); em8(c, 0x8B); em8(c, 0x5A); em8(c, 0x18); /* mov r11, [r10+24] (fb) */
    em8(c, 0x4D); em8(c, 0x85); em8(c, 0xDB);          /* test r11, r11 */
    em8(c, 0x0F); em8(c, 0x84); uint32_t wr_done_fb = c->code_len; em32(c, 0);
    em8(c, 0x4D); em8(c, 0x8B); em8(c, 0x4A); em8(c, 0x08); /* mov r9, [r10+8] (win_w) */
    em8(c, 0x4D); em8(c, 0x8B); em8(c, 0x52); em8(c, 0x10); /* mov r10, [r10+16] (win_h) */
    em8(c, 0x45); em8(c, 0x31); em8(c, 0xE4);          /* xor r12d, r12d (yy = 0) */
    uint32_t wr_y_top = c->code_len;
    em8(c, 0x4C); em8(c, 0x39); em8(c, 0xCC);          /* cmp r12, rcx (yy < h) */
    em8(c, 0x0F); em8(c, 0x8D); uint32_t wr_y_end = c->code_len; em32(c, 0);
    em8(c, 0x49); em8(c, 0x8D); em8(c, 0x1C); em8(c, 0x34); /* lea rbx, [r12+rsi] (py = y+yy) */
    em8(c, 0x48); em8(c, 0x85); em8(c, 0xDB);          /* test rbx, rbx */
    em8(c, 0x0F); em8(c, 0x88); uint32_t wr_y_skip1 = c->code_len; em32(c, 0);
    em8(c, 0x4C); em8(c, 0x39); em8(c, 0xD3);          /* cmp rbx, r10 (py >= win_h) */
    em8(c, 0x0F); em8(c, 0x8D); uint32_t wr_y_skip2 = c->code_len; em32(c, 0);
    em8(c, 0x45); em8(c, 0x31); em8(c, 0xED);          /* xor r13d, r13d (xx = 0) */
    uint32_t wr_x_top = c->code_len;
    em8(c, 0x49); em8(c, 0x39); em8(c, 0xD5);          /* cmp r13, rdx (xx < w) */
    em8(c, 0x0F); em8(c, 0x8D); uint32_t wr_x_end = c->code_len; em32(c, 0);
    em8(c, 0x49); em8(c, 0x8D); em8(c, 0x04); em8(c, 0x3D); /* lea rax, [r13+rdi] (px = x+xx) */
    em8(c, 0x48); em8(c, 0x85); em8(c, 0xC0);          /* test rax, rax */
    em8(c, 0x0F); em8(c, 0x88); uint32_t wr_x_skip1 = c->code_len; em32(c, 0);
    em8(c, 0x4C); em8(c, 0x39); em8(c, 0xC8);          /* cmp rax, r9 (px >= win_w) */
    em8(c, 0x0F); em8(c, 0x8D); uint32_t wr_x_skip2 = c->code_len; em32(c, 0);
    em8(c, 0x50);                                      /* push rax (px) */
    em8(c, 0x48); em8(c, 0x89); em8(c, 0xD8);          /* mov rax, rbx (py) */
    em8(c, 0x49); em8(c, 0x0F); em8(c, 0xAF); em8(c, 0xC1); /* imul rax, r9 */
    em8(c, 0x48); em8(c, 0x03); em8(c, 0x04); em8(c, 0x24); /* add rax, [rsp] */
    em8(c, 0x48); em8(c, 0x83); em8(c, 0xC4); em8(c, 0x08); /* add rsp, 8 */
    em8(c, 0x45); em8(c, 0x89); em8(c, 0x04); em8(c, 0x83); /* mov [r11+rax*4], r8d */
    uint32_t wr_x_next = c->code_len;
    patch32(c, wr_x_skip1, wr_x_next - (wr_x_skip1 + 4));
    patch32(c, wr_x_skip2, wr_x_next - (wr_x_skip2 + 4));
    em8(c, 0x49); em8(c, 0xFF); em8(c, 0xC5);          /* inc r13 */
    em8(c, 0xE9); uint32_t wr_jx = c->code_len; em32(c, wr_x_top - (wr_jx + 4));
    uint32_t wr_y_next = c->code_len;
    patch32(c, wr_x_end,   wr_y_next - (wr_x_end + 4));
    patch32(c, wr_y_skip1, wr_y_next - (wr_y_skip1 + 4));
    patch32(c, wr_y_skip2, wr_y_next - (wr_y_skip2 + 4));
    em8(c, 0x49); em8(c, 0xFF); em8(c, 0xC4);          /* inc r12 */
    em8(c, 0xE9); uint32_t wr_jy = c->code_len; em32(c, wr_y_top - (wr_jy + 4));
    uint32_t wr_end = c->code_len;
    patch32(c, wr_y_end,   wr_end - (wr_y_end + 4));
    patch32(c, wr_done_fb, wr_end - (wr_done_fb + 4));
    em8(c, 0x41); em8(c, 0x5D); em8(c, 0x41); em8(c, 0x5C); em8(c, 0x5B); /* pop r13,r12,rbx */
    em8(c, 0xC9); em8(c, 0xC3);

    /* 7. __rt_win_flush() */
    int f_wf = get_or_add_func(c, "__rt_win_flush");
    c->funcs[f_wf].code_off = c->code_len;
    c->funcs[f_wf].defined  = 1;
    em8(c, 0x49); em8(c, 0xBA); em64(c, 0x403800ULL);
    em8(c, 0x49); em8(c, 0x8B); em8(c, 0x3A);          /* mov rdi, [r10] */
    em8(c, 0xB8); em32(c, 21u);                        /* SYS_WIN_PRESENT */
    em8(c, 0xCD); em8(c, 0x80); em8(c, 0xC3);

    /* 8. __rt_win_poll() -> returns event type (0,1,2,3) */
    int f_wp = get_or_add_func(c, "__rt_win_poll");
    c->funcs[f_wp].code_off = c->code_len;
    c->funcs[f_wp].defined  = 1;
    em8(c, 0x49); em8(c, 0xBA); em64(c, 0x403800ULL);
    em8(c, 0x49); em8(c, 0x8B); em8(c, 0x3A);          /* mov rdi, [r10] */
    em8(c, 0x49); em8(c, 0x8D); em8(c, 0x72); em8(c, 0x40); /* lea rsi, [r10+64] */
    em8(c, 0xB8); em32(c, 22u);                        /* SYS_WIN_EVENT */
    em8(c, 0xCD); em8(c, 0x80);
    em8(c, 0x83); em8(c, 0xF8); em8(c, 0x01);          /* cmp eax, 1 */
    em8(c, 0x0F); em8(c, 0x85); uint32_t wp_jz = c->code_len; em32(c, 0);
    em8(c, 0x49); em8(c, 0xBA); em64(c, 0x403840ULL);  /* mov r10, 0x403840 */
    em8(c, 0x41); em8(c, 0x8B); em8(c, 0x02);          /* mov eax, [r10] */
    em8(c, 0xC3);
    patch32(c, wp_jz, c->code_len - (wp_jz + 4));
    em8(c, 0x31); em8(c, 0xC0); em8(c, 0xC3);          /* xor eax, eax; ret */

    /* 9. __rt_win_close() */
    int f_wcl = get_or_add_func(c, "__rt_win_close");
    c->funcs[f_wcl].code_off = c->code_len;
    c->funcs[f_wcl].defined  = 1;
    em8(c, 0x49); em8(c, 0xBA); em64(c, 0x403800ULL);
    em8(c, 0x49); em8(c, 0x8B); em8(c, 0x3A);          /* mov rdi, [r10] */
    em8(c, 0xB8); em32(c, 23u);                        /* SYS_WIN_CLOSE */
    em8(c, 0xCD); em8(c, 0x80); em8(c, 0xC3);
}

static void parse_top_level(CC *c)
{
    while (!c->had_err && c->tok != TK_EOF) {
        if (c->tok == TK_TYPEDEF) {
            next_tok(c);
            VarType ty = parse_base_type(c);
            if (c->tok == TK_ID) {
                char alias[32];
                kstrncpy(alias, c->str, sizeof(alias));
                next_tok(c);
                expect(c, ';', "expected ';' after typedef");
                if (c->typedef_cnt < CC_MAX_TYPES) {
                    kstrncpy(c->typedefs[c->typedef_cnt].name, alias, 32);
                    c->typedefs[c->typedef_cnt].base = ty;
                    c->typedef_cnt++;
                }
            } else cc_error(c, "typedef needs a name");
            continue;
        }
        if (c->tok == TK_STRUCT || c->tok == TK_UNION) {
            int union_type = c->tok == TK_UNION;
            next_tok(c);
            char tag[32] = "";
            if (c->tok == TK_ID) { kstrncpy(tag, c->str, sizeof(tag)); next_tok(c); }
            if (c->tok == '{') {
                next_tok(c);
                if (c->struct_cnt >= CC_MAX_TYPES) { cc_error(c, "too many structs"); continue; }
                StructSym *s = &c->structs[c->struct_cnt];
                kmemset(s, 0, sizeof(*s));
                kstrncpy(s->name, tag, 32);
                int32_t off = 0;
                while (!c->had_err && c->tok != '}' && c->tok != TK_EOF) {
                    VarType ft = parse_base_type(c);
                    if (c->tok != TK_ID) { cc_error(c, "struct field needs name"); break; }
                    kstrncpy(s->field_name[s->field_cnt], c->str, 32);
                    s->field_type[s->field_cnt] = ft;
                    next_tok(c);
                    int32_t fsize = ft == TY_CHAR ? 1 : 8;
                    if (union_type) s->field_off[s->field_cnt] = 0;
                    else s->field_off[s->field_cnt] = off;
                    s->field_cnt++;
                    if (union_type) { if (fsize > s->size) s->size = fsize; }
                    else off += fsize;
                    expect(c, ';', "expected ';' after struct field");
                }
                if (!union_type) s->size = off;
                if (c->tok == '}') next_tok(c);
                s->size = s->size < 8 ? 8 : (s->size + 7) & ~7;
                c->struct_cnt++;
                if (c->tok == TK_ID) {
                    char var_name[32];
                    kstrncpy(var_name, c->str, sizeof(var_name));
                    next_tok(c);
                    /* Global or local aggregate declaration handled by caller only; add global placeholder */
                    if (c->global_cnt < CC_MAX_VARS) {
                        VarSym *gv = &c->globals[c->global_cnt++];
                        kstrncpy(gv->name, var_name, 32);
                        gv->type = TY_STRUCT;
                        gv->is_global = 1;
                        gv->struct_id = c->struct_cnt - 1;
                        gv->struct_size = s->size;
                        gv->glob_off = (int32_t)c->bss_bytes;
                        c->bss_bytes += s->size;
                    }
                }
                if (c->tok == ';') next_tok(c);
            } else cc_error(c, "expected '{' after struct/union");
            continue;
        }
        if (c->tok == TK_ENUM) {
            next_tok(c);
            if (c->tok == TK_ID) next_tok(c);
            if (c->tok == '{') {
                next_tok(c);
                int64_t value = 0;
                while (!c->had_err && c->tok != '}' && c->tok != TK_EOF) {
                    if (c->tok != TK_ID) { cc_error(c, "enum needs a name"); break; }
                    char name[32];
                    kstrncpy(name, c->str, sizeof(name));
                    next_tok(c);
                    if (c->tok == '=') {
                        next_tok(c);
                        if (c->tok == TK_NUM) value = c->num;
                        else cc_error(c, "enum value must be integer");
                        next_tok(c);
                    }
                    if (c->def_cnt < CC_MAX_DEFS) {
                        kstrncpy(c->defs[c->def_cnt].name, name, 32);
                        c->defs[c->def_cnt].val = value++;
                        c->def_cnt++;
                    }
                    if (c->tok == ',') next_tok(c);
                    else break;
                }
                expect(c, '}', "expected '}' after enum");
                if (c->tok == ';') next_tok(c);
            } else cc_error(c, "expected '{' after enum");
            continue;
        }
        if (!is_type_tok(c->tok)) {
            cc_error(c, "expected top-level type");
            return;
        }
        VarType ty = parse_base_type(c);
        if (c->tok == '*') { ty = TY_PTR; next_tok(c); }
        if (c->tok != TK_ID) { cc_error(c, "expected identifier"); return; }

        char name[32];
        kstrncpy(name, c->str, sizeof(name));
        next_tok(c);

        if (c->tok != '(') {
            /* Global variable */
            if (c->global_cnt >= CC_MAX_VARS) { cc_error(c, "too many globals"); return; }
            VarSym *gv = &c->globals[c->global_cnt++];
            kstrncpy(gv->name, name, 32);
            gv->type      = ty;
            gv->is_global = 1;
            gv->glob_off  = (int32_t)c->bss_bytes;
            c->bss_bytes += 8;
            if (c->tok == '=') {
                next_tok(c);
                int neg = c->tok == '-';
                if (neg) next_tok(c);
                if (c->tok != TK_NUM) { cc_error(c, "global variables need a constant as start value"); return; }
                int64_t v = neg ? -c->num : c->num;
                kmemcpy(c->globs + gv->glob_off, &v, 8);
                next_tok(c);
            }
            expect(c, ';', "expected ';'");
            continue;
        }

        /* Function definition */
        next_tok(c);
        c->local_cnt     = 0;
        c->stack_sz      = 0;
        c->ret_patch_cnt = 0;

        int arg_cnt = 0;
        if (c->tok == TK_VOID) {
            next_tok(c);
        } else if (c->tok != ')') {
            for (;;) {
                VarType pty = parse_base_type(c);
                if (c->tok == '*') { pty = TY_PTR; next_tok(c); }
                if (c->tok != TK_ID) { cc_error(c, "expected param name"); return; }
                if (c->local_cnt >= CC_MAX_VARS) { cc_error(c, "too many parameters"); return; }
                VarSym *pv = &c->locals[c->local_cnt++];
                kstrncpy(pv->name, c->str, 32);
                pv->type      = pty;
                pv->is_global = 0;
                c->stack_sz += 8;
                pv->bp_off    = -c->stack_sz;
                arg_cnt++;
                next_tok(c);
                if (c->tok == ',') next_tok(c);
                else break;
            }
        }
        expect(c, ')', "expected ')'");

        /* Prototype declaration without body? */
        if (c->tok == ';') {
            next_tok(c);
            continue;
        }

        int fidx = get_or_add_func(c, name);
        c->funcs[fidx].code_off = c->code_len;
        c->funcs[fidx].defined  = 1;

        /* Prologue: push rbp; mov rbp, rsp; sub rsp, <frame_sz_patch> */
        em8(c, 0x55);
        em8(c, 0x48); em8(c, 0x89); em8(c, 0xE5);
        em8(c, 0x48); em8(c, 0x81); em8(c, 0xEC);
        uint32_t sub_patch = c->code_len;
        em32(c, 0);

        /* Spill System V AMD64 arguments into local parameter slots */
        for (int a = 0; a < arg_cnt && a < 6; ++a) {
            int32_t off = c->locals[a].bp_off;
            if (a == 0)      { em8(c, 0x48); em8(c, 0x89); em8(c, 0xBD); } /* mov [rbp+off], rdi */
            else if (a == 1) { em8(c, 0x48); em8(c, 0x89); em8(c, 0xB5); } /* rsi */
            else if (a == 2) { em8(c, 0x48); em8(c, 0x89); em8(c, 0x95); } /* rdx */
            else if (a == 3) { em8(c, 0x48); em8(c, 0x89); em8(c, 0x8D); } /* rcx */
            else if (a == 4) { em8(c, 0x4C); em8(c, 0x89); em8(c, 0x85); } /* r8 */
            else if (a == 5) { em8(c, 0x4C); em8(c, 0x89); em8(c, 0x8D); } /* r9 */
            em32(c, (uint32_t)off);
        }

        stmt(c);

        /* Patch local stack allocation (16-byte aligned!) */
        uint32_t alloc = (uint32_t)((c->stack_sz + 31) & ~15);
        patch32(c, sub_patch, alloc);

        /* Epilogue */
        uint32_t epi = c->code_len;
        for (int i = 0; i < c->ret_patch_cnt; ++i)
            patch32(c, c->ret_patches[i], epi - (c->ret_patches[i] + 4));
        em8(c, 0xC9); /* leave */
        em8(c, 0xC3); /* ret */
    }
}

#define CC_PP_CAP 32768

static int cc_expand_includes(const char *src, char *out, size_t cap, size_t *pos,
                              int depth, char *diag_out, size_t diag_cap)
{
    if (depth > 4) {
        if (diag_out) ksnprintf(diag_out, diag_cap, "Preprocessor: #include depth limit (>4) exceeded");
        return -1;
    }
    const char *p = src;
    int line_no = 1;
    while (*p) {
        const char *line_start = p;
        const char *ws = p;
        while (*ws == ' ' || *ws == '\t') ++ws;
        if (*ws == '#' && kstrncmp(ws + 1, "include", 7) == 0 && (ws[8] == ' ' || ws[8] == '\t' || ws[8] == '"')) {
            const char *q = ws + 8;
            while (*q == ' ' || *q == '\t') ++q;
            if (*q == '"') {
                ++q;
                char inc_name[128];
                size_t ni = 0;
                while (*q && *q != '"' && *q != '\n' && ni + 1 < sizeof(inc_name))
                    inc_name[ni++] = *q++;
                inc_name[ni] = '\0';
                while (*p && *p != '\n') ++p;
                if (*p == '\n') { ++p; ++line_no; }

                char path_try[160];
                const void *idata = 0;
                size_t isz = 0;
                int found = 0;
                if (inc_name[0] == '/') {
                    if (vfs_read_file(inc_name, &idata, &isz) == 0 && idata) found = 1;
                } else {
                    ksnprintf(path_try, sizeof(path_try), "/home/%s", inc_name);
                    if (vfs_read_file(path_try, &idata, &isz) == 0 && idata) {
                        found = 1;
                    } else {
                        ksnprintf(path_try, sizeof(path_try), "/include/%s", inc_name);
                        if (vfs_read_file(path_try, &idata, &isz) == 0 && idata) found = 1;
                    }
                }
                if (!found) {
                    if (diag_out) ksnprintf(diag_out, diag_cap, "Line %d: cannot open include '%s'", line_no - 1, inc_name);
                    return -1;
                }
                char *ibuf = (char *)kmalloc(isz + 1);
                if (!ibuf) {
                    if (diag_out) kstrncpy(diag_out, "Preprocessor: out of heap memory", diag_cap);
                    return -1;
                }
                kmemcpy(ibuf, idata, isz);
                ibuf[isz] = '\0';
                int rc = cc_expand_includes(ibuf, out, cap, pos, depth + 1, diag_out, diag_cap);
                kfree(ibuf);
                if (rc != 0) return -1;
                if (*pos + 1 < cap) out[(*pos)++] = '\n';
                continue;
            }
        }
        p = line_start;
        while (*p) {
            if (*pos + 1 >= cap) {
                if (diag_out) kstrncpy(diag_out, "Preprocessor: expanded source too large (>32 KiB)", diag_cap);
                return -1;
            }
            char ch = *p++;
            out[(*pos)++] = ch;
            if (ch == '\n') { ++line_no; break; }
        }
    }
    out[*pos] = '\0';
    return 0;
}

int cc_compile_source(const char *src, const char *out_vfs_path,
                      char *diag_out, size_t diag_cap)
{
    if (!src || !out_vfs_path)
        return -1;

    char *pp_src = (char *)kmalloc(CC_PP_CAP);
    if (!pp_src) {
        if (diag_out) kstrncpy(diag_out, "Out of heap memory", diag_cap);
        return -1;
    }
    size_t pp_pos = 0;
    if (cc_expand_includes(src, pp_src, CC_PP_CAP, &pp_pos, 0, diag_out, diag_cap) != 0) {
        kfree(pp_src);
        return -2;
    }

    CC *c = (CC *)kcalloc(1, sizeof(CC));
    uint8_t *elf = (uint8_t *)kcalloc(1, CC_CODE_OFF + CC_CODE_CAP);
    if (!c || !elf) {
        kfree(pp_src); kfree(c); kfree(elf);
        if (diag_out) kstrncpy(diag_out, "Out of heap memory", diag_cap);
        return -1;
    }

    c->code   = elf + CC_CODE_OFF;
    c->globs  = elf + CC_GLOB_OFF;
    c->rodata = elf + CC_DATA_OFF;
    c->p      = pp_src;
    c->line   = 1;

    /* _start at ELF_VBASE + CC_CODE_OFF (code_off 0): call main; mov rdi, rax; mov eax, 60; int 0x80 */
    int main_idx = get_or_add_func(c, "main");
    add_call(c, (uint32_t)main_idx);
    em8(c, 0x48); em8(c, 0x89); em8(c, 0xC7); /* mov rdi, rax */
    em8(c, 0xB8); em32(c, 60);               /* mov eax, 60 (SYS_EXIT) */
    em8(c, 0xCD); em8(c, 0x80);               /* int 0x80 */

    emit_runtime(c);

    next_tok(c);
    parse_top_level(c);

    if (!c->had_err && !c->funcs[main_idx].defined)
        cc_error(c, "missing 'main()' function");

    if (!c->had_err) {
        for (int i = 0; i < c->patch_cnt; ++i) {
            uint32_t fidx = c->patches[i].func_idx;
            if (fidx >= (uint32_t)c->func_cnt || !c->funcs[fidx].defined) {
                char msg[64];
                ksnprintf(msg, sizeof(msg), "undefined function '%s'",
                          (fidx < (uint32_t)c->func_cnt) ? c->funcs[fidx].name : "?");
                cc_error(c, msg);
                break;
            }
            uint32_t po  = c->patches[i].patch_off;
            uint32_t tgt = c->funcs[fidx].code_off;
            patch32(c, po, tgt - (po + 4));
        }
    }

    if (c->had_err) {
        if (diag_out) kstrncpy(diag_out, c->err_msg, diag_cap);
        kfree(pp_src); kfree(c); kfree(elf);
        return -2;
    }

    uint32_t filesz = CC_CODE_OFF + c->code_len;
    uint32_t memsz  = filesz;

    /* Fill Elf64_Ehdr (64B) at elf[0] */
    elf[0] = 0x7F; elf[1] = 'E'; elf[2] = 'L'; elf[3] = 'F';
    elf[4] = 2; elf[5] = 1; elf[6] = 1; /* ELF64, Little-Endian, EV_CURRENT */
    *(uint16_t *)(elf + 16) = 2;         /* ET_EXEC */
    *(uint16_t *)(elf + 18) = 62;        /* EM_X86_64 */
    *(uint32_t *)(elf + 20) = 1;
    *(uint64_t *)(elf + 24) = ELF_VBASE + CC_CODE_OFF; /* e_entry = _start */
    *(uint64_t *)(elf + 32) = 64;        /* e_phoff */
    *(uint16_t *)(elf + 52) = 64;        /* e_ehsize */
    *(uint16_t *)(elf + 54) = 56;        /* e_phentsize */
    *(uint16_t *)(elf + 56) = 1;         /* e_phnum */

    /* Fill Elf64_Phdr (56B) at elf[64] */
    uint8_t *ph = elf + 64;
    *(uint32_t *)(ph + 0)  = 1;          /* PT_LOAD */
    *(uint32_t *)(ph + 4)  = 7;          /* PF_R | PF_W | PF_X */
    *(uint64_t *)(ph + 8)  = 0;          /* p_offset */
    *(uint64_t *)(ph + 16) = ELF_VBASE;  /* p_vaddr */
    *(uint64_t *)(ph + 24) = ELF_VBASE;  /* p_paddr */
    *(uint64_t *)(ph + 32) = filesz;     /* p_filesz */
    *(uint64_t *)(ph + 40) = memsz;      /* p_memsz */
    *(uint64_t *)(ph + 48) = 0x1000;     /* p_align */

    int wrc = vfs_write_file(out_vfs_path, elf, filesz);
    if (wrc != 0) {
        if (diag_out) ksnprintf(diag_out, diag_cap, "Failed writing %s", out_vfs_path);
        kfree(pp_src); kfree(c); kfree(elf);
        return -3;
    }

    if (diag_out) {
        ksnprintf(diag_out, diag_cap, "OK: compiled -> %s (%u B text, %u B ELF)",
                  out_vfs_path, c->code_len, filesz);
    }
    kfree(pp_src);
    kfree(c);
    kfree(elf);
    return 0;
}

int cc_compile_file(const char *src_vfs_path, const char *out_vfs_path,
                    char *diag_out, size_t diag_cap)
{
    const void *data = 0;
    size_t sz = 0;
    if (vfs_read_file(src_vfs_path, &data, &sz) != 0 || !data) {
        if (diag_out) ksnprintf(diag_out, diag_cap, "Source not found: %s", src_vfs_path);
        return -1;
    }
    char *buf = (char *)kmalloc(sz + 1);
    if (!buf) return -1;
    kmemcpy(buf, data, sz);
    buf[sz] = '\0';
    int rc = cc_compile_source(buf, out_vfs_path, diag_out, diag_cap);
    kfree(buf);
    return rc;
}
