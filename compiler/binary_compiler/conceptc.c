/* conceptc - a minimal Concept to C compiler.
 * Reads a subset of the Concept language and writes one self-contained C file
 * (runtime included) that any C99 compiler can turn into a program for
 * Linux or Windows on amd64, i386, arm or arm64.
 * Build:  cc -O2 -o conceptc conceptc.c      (needs rt_embed.h, see Makefile)
 *
 * How the compiler is organized (in the order of the file):
 *   1. utilities        errors, warnings, memory arenas, hash maps, growable buffers
 *   2. lexer            tokenize(): source text -> tokens
 *   3. parser           parse_program() and friends: tokens -> classes made of Node trees; also
 *                       'define' macro expansion (expand_macros) and 'include' / 'import'
 *   4. code generation  gen_expr() / gen_stmt() / gen_method(): Node trees -> C text. Values are
 *                       reference counted tagged values (V); numbers that provably stay numbers
 *                       are plain C long long / double (infer_types). Every expression result is a
 *                       CExpr: a C expression plus a flag telling whether the caller owns a reference.
 *   5. big methods      outline_method(): --max-func-size cuts a huge method in several C functions
 *   6. warnings         run_warnings(): the compile-time warnings (codes 10001 ...)
 *   7. class setup      resolve_inheritance(): copies inherited members into the subclasses
 *   8. output           generate_c(): the whole C program; with --max-c-size the code is packed into
 *                       several files (pack_* functions)
 *   9. concept.ini and Windows icons
 *  10. driver           main(): options, calls the stages above, then runs the C compiler
 *
 * Naming: g_* are global variables, gen_* generate C, parse_* build the tree, warn_* are warning
 * checks, ti_* are parts of the type inference, pack_* belong to --max-c-size.
 * Generated C names: l_<x> a local, n_<x> a typed numeric local, t<N> a temporary, L<N> a string
 * literal, m_<class>_<method> a method, c<N> a condition, Lc<N> a continue label. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <math.h>
#include <ctype.h>
#include "rt_embed.h"
#include "native_embed.h"
#include "builtin_embed.h"
#include "regex_embed.h"
#include "async_embed.h"
#include <time.h>

/* ------------------------------------------------------------ utilities */
static const char *g_file = "input";

/* Reports a fatal compile error as <file>:<line>: error: ... and exits. */
static void compile_error(int line, const char *f, ...) {
    va_list ap;
    fprintf(stderr, "%s:%d: error: ", g_file, line);
    va_start(ap, f);
    vfprintf(stderr, f, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(1);
}
/* compile-time warnings (codes as in the interpreter: 10001 .. 10009; 10010 .. 10016 are new) */
static int g_wextra = 0, g_warn_on = 1, g_nwarn = 0, g_inbuiltin = 0, g_werror = 0;
typedef struct {
    const char *file;
    int line, on;
} WarnToggle;
/* the '#pragma warnings on|off' toggles seen so far */
static WarnToggle *g_wtog;
static int g_nwtog;
static void record_warning_pragma(const char *file, int line, int on) {
    g_wtog = (WarnToggle *)realloc(g_wtog, (g_nwtog + 1) * sizeof(WarnToggle));
    g_wtog[g_nwtog].file = file;
    g_wtog[g_nwtog].line = line;
    g_wtog[g_nwtog].on = on;
    g_nwtog++;
}
/* Is '#pragma warnings' on at this file/line? The nearest toggle at or before the line wins. */
static int warnings_enabled_at(const char *file, int line) {
    int i, on = 1, best = -1;
    for (i = 0; i < g_nwtog; i++)
        if (!strcmp(g_wtog[i].file, file) && g_wtog[i].line <= line && g_wtog[i].line >= best) {
            best = g_wtog[i].line;
            on = g_wtog[i].on;
        }
    return on;
}
typedef struct {
    int line, seq;
    char *s;
} WarnMsg;
static WarnMsg *g_wq;
static int g_nwq, g_wq_on;
/* Prints a warning (or queues it, see g_wq_on, so that the warnings of one method come out sorted by line). */
static void report_warning(const char *file, int line, int code, const char *f, ...) {
    va_list ap;
    char buf[1024];
    int k;
    if (!g_warn_on || g_inbuiltin || !warnings_enabled_at(file, line))
        return;
    k = snprintf(buf, sizeof buf, "%s:%d: warning %d: ", file, line, code);
    va_start(ap, f);
    vsnprintf(buf + k, sizeof buf - k, f, ap);
    va_end(ap);
    g_nwarn++;
    if (g_wq_on) {
        g_wq = (WarnMsg *)realloc(g_wq, (g_nwq + 1) * sizeof(WarnMsg));
        g_wq[g_nwq].line = line;
        g_wq[g_nwq].seq = g_nwq;
        g_wq[g_nwq].s = strdup(buf);
        g_nwq++;
    } else
        fprintf(stderr, "%s\n", buf);
}
/* qsort comparator for queued warnings: by line, then in the order they were produced. */
static int warning_order(const void *x, const void *y) {
    const WarnMsg *a = (const WarnMsg *)x, *b = (const WarnMsg *)y;
    return a->line != b->line ? a->line - b->line : a->seq - b->seq;
}
/* Prints the queued warnings sorted by line and empties the queue. */
static void flush_queued_warnings(void) {
    int i;
    if (g_nwq > 1) qsort(g_wq, g_nwq, sizeof(WarnMsg), warning_order);
    for (i = 0; i < g_nwq; i++) {
        fprintf(stderr, "%s\n", g_wq[i].s);
        free(g_wq[i].s);
    }
    g_nwq = 0;
}
/* calloc that never returns NULL: exits when memory runs out. */
static void *xmalloc(size_t n) {
    void *p = calloc(1, n ? n : 1);
    if (!p) {
        fprintf(stderr, "out of memory\n");
        exit(1);
    }
    return p;
}
/* syntax tree nodes and names are never freed one by one: they come from big blocks (no per-allocation overhead, no fragmentation) */
static void *arena_alloc(size_t n) {
    static char *cur;
    static size_t left;
    if (n >= 4096)
        return xmalloc(n);
    n = (n + 7) & ~(size_t)7;
    if (left < n) {
        cur = (char *)xmalloc((size_t)1 << 18);
        left = (size_t)1 << 18;
    }
    {
        void *r = cur;
        cur += n;
        left -= n;
        return r;
    }
}
/* Copies n bytes of s to the arena as a NUL-terminated string (never freed). */
static char *arena_strndup(const char *s, size_t n) {
    char *r = (char *)arena_alloc(n + 1);
    memcpy(r, s, n);
    return r;
}
static char *arena_strdup(const char *s) {
    return arena_strndup(s, strlen(s));
}
/* while a method is generated, the strings made by xfmt (expression text, temporary names) are remembered and freed all together afterwards */
static char **g_trk;
static size_t g_ntrk, g_ctrk;
static int g_trk_on;
/* Frees every string that format_alloc made since the last call (used after each generated method). */
static void release_tracked_strings(void) {
    size_t i;
    for (i = 0; i < g_ntrk; i++)
        free(g_trk[i]);
    g_ntrk = 0;
    if (g_ctrk > 65536) {
        free(g_trk);
        g_trk = 0;
        g_ctrk = 0;
    }
}
/* printf into a malloc'ed string. While a method is generated (g_trk_on) the result is remembered
   and freed in bulk by release_tracked_strings(), so the code generator can ignore ownership of its text. */
static char *format_alloc_v(const char *f, va_list ap) {
    va_list c;
    int n;
    char *r;
    char tmp[512];
    va_copy(c, ap);
    n = vsnprintf(tmp, sizeof tmp, f, c);
    va_end(c);
    r = (char *)xmalloc((size_t)n + 1);
    if (n < (int)sizeof tmp)
        memcpy(r, tmp, (size_t)n + 1);
    else
        vsnprintf(r, (size_t)n + 1, f, ap);
    if (g_trk_on) {
        if (g_ntrk == g_ctrk) {
            g_ctrk = g_ctrk ? g_ctrk * 2 : 1024;
            g_trk = (char **)realloc(g_trk, g_ctrk * sizeof(char *));
        }
        g_trk[g_ntrk++] = r;
    }
    return r;
}
static char *format_alloc(const char *f, ...) {
    va_list ap;
    char *r;
    va_start(ap, f);
    r = format_alloc_v(f, ap);
    va_end(ap);
    return r;
}

/* hash set of strings with an int value (a name -> index map) */
typedef struct {
    char **k;
    int *v;
    unsigned mask, cnt;
} StrMap;
/* djb2 hash of n bytes. */
static unsigned string_hash(const char *s, size_t n) {
    unsigned h = 5381;
    size_t i;
    for (i = 0; i < n; i++)
        h = h * 33 + (unsigned char)s[i];
    return h;
}
/* Value stored for the key s, or -1 when the key is missing. */
static int strmap_get(StrMap *t, const char *s) {
    unsigned h;
    if (!t->k)
        return -1;
    for (h = string_hash(s, strlen(s)) & t->mask; t->k[h]; h = (h + 1) & t->mask)
        if (!strcmp(t->k[h], s))
            return t->v[h];
    return -1;
}
static void strmap_put(StrMap *t, const char *s, int v) { /* s must stay valid; an existing key keeps its value */
    unsigned h;
    if (!t->k) {
        t->mask = 1023;
        t->k = (char **)calloc(t->mask + 1, sizeof(char *));
        t->v = (int *)calloc(t->mask + 1, sizeof(int));
    }
    for (h = string_hash(s, strlen(s)) & t->mask; t->k[h]; h = (h + 1) & t->mask)
        if (!strcmp(t->k[h], s))
            return;
    t->k[h] = (char *)s;
    t->v[h] = v;
    t->cnt++;
    if (t->cnt * 2 > t->mask) {
        char **ok = t->k;
        int *ov = t->v;
        unsigned om = t->mask, j;
        t->mask = (om + 1) * 2 - 1;
        t->k = (char **)calloc(t->mask + 1, sizeof(char *));
        t->v = (int *)calloc(t->mask + 1, sizeof(int));
        for (j = 0; j <= om; j++)
            if (ok[j]) {
                unsigned q = string_hash(ok[j], strlen(ok[j])) & t->mask;
                while (t->k[q])
                    q = (q + 1) & t->mask;
                t->k[q] = ok[j];
                t->v[q] = ov[j];
            }
        free(ok);
        free(ov);
    }
}

static void report_memory(const char *what) { /* CONCEPTC_MEM=1: the memory in use after each phase, on stderr (Linux) */
    static int on = -1;
    if (on < 0)
        on = getenv("CONCEPTC_MEM") != 0;
    if (on) {
        FILE *f = fopen("/proc/self/statm", "r");
        long a = 0, r = 0;
        if (f) {
            if (fscanf(f, "%ld %ld", &a, &r) != 2)
                r = 0;
            fclose(f);
        }
        fprintf(stderr, "conceptc: %-10s %6ld MB resident\n", what, r * 4096 / 1048576);
    }
}
typedef struct {
    char *p;
    size_t n, cap;
} Buf;
/* Appends n bytes to a growable buffer (always kept NUL-terminated). Growth is x2 up to 1 MB, then +25%. */
static void buf_put(Buf *b, const char *s, size_t n) {
    if (b->n + n + 1 > b->cap) {
        b->cap = b->n + n + 1;
        b->cap += b->cap < ((size_t)1 << 20) ? b->cap : b->cap / 4;
        b->p = (char *)realloc(b->p, b->cap);
        if (!b->p)
            exit(1);
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}
static void buf_puts(Buf *b, const char *s) {
    buf_put(b, s, strlen(s));
}
static size_t g_maxfn = 0; /* --max-func-size: a method with more C than this is cut in several functions (0: not cut) */
static int g_ol_force = 0; /* CONCEPTC_OUTLINE (tests): cut every method that can be cut, in pieces of g_maxfn bytes */
static size_t g_maxc = 0;  /* --max-c-size: the maximum size of a C file, 0: one file */
static int g_regex;        /* the program uses RegExp (the regular expression engine is emitted) */
static int g_async;        /* the program uses await or __resolve (the coroutine runtime is emitted) */
static int g_regex_lit;    /* a /regex/ literal was lexed */
static Buf g_inctext;      /* the text of every included file (the built-in classes they use must be loaded too) */
static void buf_printf(Buf *b, const char *f, ...) {
    va_list ap;
    char *s;
    va_start(ap, f);
    s = format_alloc_v(f, ap);
    va_end(ap);
    if (g_trk_on)
        g_ntrk--; /* freed here, so not remembered */
    buf_puts(b, s);
    free(s);
}

/* ------------------------------------------------------------ lexer */
enum { K_EOF, K_NUM, K_STR, K_ID, K_OP, K_REGEX };
typedef struct {
    int isexpr;
    char *text;
    size_t len;
    int line;
} StrPart;
typedef struct {
    int k;
    int line;
    char *s;
    union {
        double n;
        StrPart *parts;
    };
    int np;
} Tok; /* n: number tokens; parts: string tokens */
typedef struct {
    Tok *t;
    int n, cap, p;
} Toks;

/* Appends a token to the token list. */
static void tokens_push(Toks *T, Tok t) {
    if (T->n == T->cap) {
        T->cap = T->cap ? T->cap + T->cap / 2 + 16 : 256;
        T->t = (Tok *)realloc(T->t, T->cap * sizeof(Tok));
    }
    T->t[T->n++] = t;
}
static int is_ident_start(int c) {
    return isalpha(c) || c == '_' || c >= 128;
}
static int is_ident_char(int c) {
    return isalnum(c) || c == '_' || c >= 128;
}

/* a '/' starts a regular expression after an operator (except ) ] ;) or a keyword, as in the interpreter */
static int slash_starts_regex(Toks *T) {
    Tok *p;
    static const char *kw[] = {"return", "echo",  "case", "throw", "delete", "typeof", "classof",
                               "length", "value", "in",   "new",   "await",  0};
    int i;
    if (T->n == 0)
        return 0;
    p = &T->t[T->n - 1];
    if (p->k == K_OP)
        return strcmp(p->s, ")") && strcmp(p->s, "]") && strcmp(p->s, ";");
    if (p->k == K_ID) {
        for (i = 0; kw[i]; i++)
            if (!strcmp(p->s, kw[i]))
                return 1;
    }
    return 0;
}
/* identifiers are interned: equal spellings are the same pointer, so a name test is a pointer comparison */
static char **g_itab;
static unsigned g_imask, g_icount;
static unsigned ident_hash(const char *s, size_t n) {
    unsigned h = 5381;
    size_t i;
    for (i = 0; i < n; i++)
        h = h * 33 + (unsigned char)s[i];
    return h;
}
/* Returns the unique copy of an identifier. Two equal names are the same pointer afterwards,
   so the parser compares names with == instead of strcmp (open-addressing hash table, doubles when half full). */
static char *intern_ident(const char *s, size_t n) {
    unsigned h = ident_hash(s, n), k;
    if (!g_itab) {
        g_imask = 4095;
        g_itab = (char **)calloc(g_imask + 1, sizeof(char *));
    }
    for (k = h & g_imask; g_itab[k]; k = (k + 1) & g_imask)
        if (!strncmp(g_itab[k], s, n) && !g_itab[k][n])
            return g_itab[k];
    g_itab[k] = arena_strndup(s, n);
    g_icount++;
    if (g_icount * 2 > g_imask) { /* grow */
        char **old = g_itab;
        unsigned om = g_imask, j;
        char *r = g_itab[k];
        g_imask = (om + 1) * 2 - 1;
        g_itab = (char **)calloc(g_imask + 1, sizeof(char *));
        for (j = 0; j <= om; j++)
            if (old[j]) {
                unsigned q = ident_hash(old[j], strlen(old[j])) & g_imask;
                while (g_itab[q])
                    q = (q + 1) & g_imask;
                g_itab[q] = old[j];
            }
        free(old);
        return r;
    }
    return g_itab[k];
}
/* The lexer: turns source text into tokens. Handles #, // and block comments, numbers (decimal and 0x),
   identifiers (and @constants), strings with escapes and $name / ${expr} interpolation (split in Part pieces),
   /regex/flags literals, and operators (longest match first). 'line0' is the line number of the first character. */
static void tokenize(Toks *T, const char *s, int line0) {
    int line = line0;
    size_t i = 0, len = strlen(s);
    static const char *ops3[] = {"<<=", ">>=", 0};
    static const char *ops2[] = {"=>", "=&", "==", "!=", "<=", ">=", "&&", "||", "??", "++", "--", "+=",
                                 "-=", "*=", "/=", "%=", "&=", "^=", "|=", "<<", ">>", "->", "::", 0};
    while (i < len) {
        int c = (unsigned char)s[i];
        Tok t;
        memset(&t, 0, sizeof t);
        t.line = line;
        if (c == '\n') {
            line++;
            i++;
            continue;
        }
        if (isspace(c)) {
            i++;
            continue;
        }
        if (c == '#') { /* a line that starts with # is a comment (#!/usr/local/bin/... works) */
            size_t b = i;
            while (b > 0 && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r'))
                b--;
            if (b == 0 || s[b - 1] == '\n') {
                while (i < len && s[i] != '\n')
                    i++;
                continue;
            }
        }
        if (c == '/' && i + 1 < len && s[i + 1] != '/' && s[i + 1] != '*' && slash_starts_regex(T)) { /* /pattern/img */
            size_t j = i + 1;
            int fl = 0;
            Buf pb = {0, 0, 0};
            while (j < len && s[j] != '/' && s[j] != '\n') {
                if (s[j] == '\\' && j + 1 < len) {
                    buf_put(&pb, s + j, 2);
                    j += 2;
                } else {
                    buf_put(&pb, s + j, 1);
                    j++;
                }
            }
            if (j < len && s[j] == '/') {
                j++;
                while (j < len && (s[j] == 'i' || s[j] == 'm' || s[j] == 'g')) {
                    fl |= s[j] == 'i' ? 1 : s[j] == 'm' ? 2 : 8;
                    j++;
                }
                t.k = K_REGEX;
                t.s = pb.p ? pb.p : arena_strdup("");
                t.n = fl;
                i = j;
                g_regex_lit = 1;
                tokens_push(T, t);
                continue;
            }
        }
        if (c == '/' && i + 1 < len && s[i + 1] == '/') {
            /* "define NAME //": the macro comments out the rest of the line where it is used (marker token) */
            if (T->n >= 2 && T->t[T->n - 1].line == line && T->t[T->n - 2].line == line && T->t[T->n - 2].k == K_ID && T->t[T->n - 2].s &&
                !strcmp(T->t[T->n - 2].s, "define")) {
                Tok m;
                memset(&m, 0, sizeof m);
                m.k = K_ID;
                m.s = intern_ident("\001LC", 3);
                m.line = line;
                tokens_push(T, m);
            }
            while (i < len && s[i] != '\n')
                i++;
            continue;
        }
        if (c == '/' && i + 1 < len && s[i + 1] == '*') {
            i += 2;
            while (i + 1 < len && !(s[i] == '*' && s[i + 1] == '/')) {
                if (s[i] == '\n')
                    line++;
                i++;
            }
            i += 2;
            continue;
        }
        if (isdigit(c)) {
            char *end;
            if (c == '0' && i + 1 < len && (s[i + 1] == 'x' || s[i + 1] == 'X'))
                t.n = (double)strtoull(s + i + 2, &end, 16);
            else
                t.n = strtod(s + i, &end);
            t.k = K_NUM;
            i = (size_t)(end - s);
            tokens_push(T, t);
            continue;
        }
        if (c == '@' && i + 1 < len && is_ident_start((unsigned char)s[i + 1])) { /* @line, @filename, @class ... (compile-time constants) */
            size_t j = i + 1;
            while (j < len && is_ident_char((unsigned char)s[j]))
                j++;
            t.k = K_ID;
            t.s = intern_ident(s + i, j - i);
            i = j;
            tokens_push(T, t);
            continue;
        }
        if (is_ident_start(c)) {
            size_t j = i;
            while (j < len && is_ident_char((unsigned char)s[j]))
                j++;
            t.k = K_ID;
            t.s = intern_ident(s + i, j - i);
            i = j;
            tokens_push(T, t);
            continue;
        }
        if (c == '"' || c == '\'') {
            int q = c;
            Buf cur = {0, 0, 0};
            StrPart *ps = 0;
            int np = 0, cp = 0;
            i++;
            for (;;) {
                if (i >= len)
                    compile_error(line, "unterminated string");
                c = (unsigned char)s[i];
                if (c == q) {
                    i++;
                    break;
                }
                if (c == '\n')
                    line++;
                if (c == '\\' && i + 1 < len) {
                    int e = (unsigned char)s[i + 1];
                    i += 2;
                    switch (e) {
                        case 'n':
                            buf_put(&cur, "\n", 1);
                            break;
                        case 't':
                            buf_put(&cur, "\t", 1);
                            break;
                        case 'r':
                            buf_put(&cur, "\r", 1);
                            break;
                        case 'x': { /* \xH or \xHH */
                            int v = 0, nd = 0;
                            while (nd < 2 && i < len && isxdigit((unsigned char)s[i])) {
                                int h = s[i];
                                v = v * 16 + (h <= '9' ? h - '0' : (h | 32) - 'a' + 10);
                                i++;
                                nd++;
                            }
                            if (nd) {
                                char ch = (char)v;
                                buf_put(&cur, &ch, 1);
                            }
                            break;
                        }
                        case '0':
                        case '1':
                        case '2':
                        case '3':
                        case '4':
                        case '5':
                        case '6':
                        case '7': { /* octal: up to 3 digits */
                            int v = e - '0', nd = 1;
                            while (nd < 3 && i < len && s[i] >= '0' && s[i] <= '7') {
                                v = v * 8 + (s[i] - '0');
                                i++;
                                nd++;
                            }
                            {
                                char ch = (char)v;
                                buf_put(&cur, &ch, 1);
                            }
                            break;
                        }
                        case 'a':
                            buf_put(&cur, "\a", 1);
                            break;
                        case 'b':
                            buf_put(&cur, "\b", 1);
                            break;
                        case 'f':
                            buf_put(&cur, "\f", 1);
                            break;
                        case 'v':
                            buf_put(&cur, "\v", 1);
                            break;
                        default: {
                            char ch = (char)e;
                            buf_put(&cur, &ch, 1);
                        }
                    }
                    continue;
                }
                if (q == '"' && c == '$' && i + 1 < len && s[i + 1] == '{') {
                    size_t j = i + 2;
                    int depth = 1;
                    StrPart pa;
                    while (j < len && depth) {
                        if (s[j] == '{')
                            depth++;
                        else if (s[j] == '}')
                            depth--;
                        if (depth)
                            j++;
                    }
                    if (j >= len)
                        compile_error(line, "unterminated ${...} in string");
                    if (np == cp) {
                        cp = cp ? cp * 2 : 4;
                        ps = (StrPart *)realloc(ps, cp * sizeof(StrPart));
                    }
                    pa.isexpr = 0;
                    pa.text = cur.p ? cur.p : arena_strdup("");
                    pa.len = cur.n;
                    pa.line = line;
                    ps[np++] = pa;
                    cur.p = 0;
                    cur.n = cur.cap = 0;
                    if (np == cp) {
                        cp = cp ? cp * 2 : 4;
                        ps = (StrPart *)realloc(ps, cp * sizeof(StrPart));
                    }
                    pa.isexpr = 1;
                    pa.text = arena_strndup(s + i + 2, j - i - 2);
                    pa.len = j - i - 2;
                    pa.line = line;
                    ps[np++] = pa;
                    i = j + 1;
                    continue;
                }
                if (q == '"' && c == '$' && i + 1 < len && is_ident_start((unsigned char)s[i + 1])) {
                    size_t j = i + 1;
                    StrPart pa;
                    while (j < len && is_ident_char((unsigned char)s[j]))
                        j++;
                    if (np == cp) {
                        cp = cp ? cp * 2 : 4;
                        ps = (StrPart *)realloc(ps, cp * sizeof(StrPart));
                    }
                    pa.isexpr = 0;
                    pa.text = cur.p ? cur.p : arena_strdup("");
                    pa.len = cur.n;
                    pa.line = line;
                    ps[np++] = pa;
                    cur.p = 0;
                    cur.n = cur.cap = 0;
                    if (np == cp) {
                        cp = cp ? cp * 2 : 4;
                        ps = (StrPart *)realloc(ps, cp * sizeof(StrPart));
                    }
                    pa.isexpr = 1;
                    pa.text = arena_strndup(s + i + 1, j - i - 1);
                    pa.len = j - i - 1;
                    pa.line = line;
                    ps[np++] = pa;
                    i = j;
                    continue;
                }
                buf_put(&cur, s + i, 1);
                i++;
            }
            if (np == cp) {
                cp = cp ? cp * 2 : 4;
                ps = (StrPart *)realloc(ps, cp * sizeof(StrPart));
            }
            {
                StrPart pa;
                pa.isexpr = 0;
                pa.text = cur.p ? cur.p : arena_strdup("");
                pa.len = cur.n;
                pa.line = line;
                ps[np++] = pa;
            }
            t.k = K_STR;
            t.parts = ps;
            t.np = np;
            tokens_push(T, t);
            continue;
        }
        { /* operators */
            int k, found = 0;
            for (k = 0; ops3[k]; k++)
                if (!strncmp(s + i, ops3[k], 3)) {
                    t.s = arena_strdup(ops3[k]);
                    i += 3;
                    found = 1;
                    break;
                }
            if (!found)
                for (k = 0; ops2[k]; k++)
                    if (!strncmp(s + i, ops2[k], 2)) {
                        t.s = arena_strdup(ops2[k]);
                        i += 2;
                        found = 1;
                        break;
                    }
            if (!found) {
                if (!strchr("+-*/%<>=!~&|^?:;,.()[]{}", c))
                    compile_error(line, "unexpected character '%c'", c);
                t.s = arena_strndup(s + i, 1);
                i++;
            }
            t.k = K_OP;
            tokens_push(T, t);
        }
    }
    {
        Tok e;
        memset(&e, 0, sizeof e);
        e.k = K_EOF;
        e.line = line;
        tokens_push(T, e);
    }
}

/* ------------------------------------------------------------ AST */
enum {
    N_NUM,
    N_STR,
    N_ID,
    N_MEMBER,
    N_INDEX,
    N_CALL,
    N_NEW,
    N_UN,
    N_PRE,
    N_POST,
    N_BIN,
    N_ASG,
    N_ARR,
    N_PAIR,
    N_COMMA,
    N_FUNC,
    N_COND, /* a ? b : c */
    S_VAR,
    S_EXPR,
    S_IF,
    S_WHILE,
    S_DO,
    S_FOR,
    S_RET,
    S_BRK,
    S_CONT,
    S_ECHO,
    S_BLOCK,
    S_TRY,
    S_THROW,
    S_SWITCH
};
typedef struct Node Node;
struct Node {
    int k, line;
    char *s;
    union {
        double n;
        StrPart *parts;
    }; /* n: numbers and flags; parts: string literals */
    Node *a, *b;
    Node **list;
    int nl, np;
};
typedef struct {
    Node base;
    Node *c, *d;
} NodeX; /* if (c: else), ?: (a: condition, b: if true, c: if false) and for (c: step, d: body) have more children */
#define NC(n) (((n)->k == S_IF || (n)->k == S_FOR || (n)->k == N_COND) ? ((NodeX *)(n))->c : (Node *)0)
#define ND(n) (((n)->k == S_IF || (n)->k == S_FOR) ? ((NodeX *)(n))->d : (Node *)0)
/* Allocates a syntax tree node from the arena (S_IF and S_FOR get the larger NodeX with two extra children). */
static Node *new_node(int k, int line) {
    Node *n = (Node *)arena_alloc(k == S_IF || k == S_FOR || k == N_COND ? sizeof(NodeX) : sizeof(Node));
    n->k = k;
    n->line = line;
    return n;
}
/* Appends a child to node->list. */
static void node_add(Node *n, Node *x) {
    n->list = (Node **)realloc(n->list, (n->nl + 1) * sizeof(Node *));
    n->list[n->nl++] = x;
}

typedef struct {
    char *name;
    Node *def;
    int ref;
    char *type;
    int tline;
} Param; /* ref: by-reference (var) parameter */
typedef struct {
    char *name;
    Node *init;
} Field;
typedef struct {
    char *name;
    Param *params;
    int np;
    Node *body;
    int line;
    int st;
    char *impl;
} Method; /* impl: the class that defines an inherited method */
typedef struct {
    char *name, *get, *set;
    int line;
} Prop;
typedef struct {
    char *name;
    Field *f;
    int nf;
    Method *m;
    int nm;
    int ctor;
    int line;
    Prop *pr;
    int npr;
    int bi;
    char **par;
    int npar;
    int hasinit;
    char *file;
    int used;
    char **ovr;
    int novr;
} Class;
static Class *g_cls;
static int g_ncls;
static const char *g_curmeth = ""; /* method being parsed (for @member) */
static int g_trace = 1;            /* call stack and line tracking for runtime errors (--no-trace turns it off) */
/* g_inbuiltin: parsing the embedded built-in classes (declared with the warnings state) */
static Class *g_curcls; /* the class being parsed */
static int g_nanon; /* counter that names anonymous functions */
typedef struct {
    char *name;
    Tok *body;
    int nb;
    const char *file;
    int line;
} Macro;
static Macro *g_mac;
static int g_nmac;
static Macro g_oldmac;
static int g_hadold;
static void expand_macros(Toks *T, int from, Macro *ms, int n, Macro *extra, int nextra);

typedef struct {
    Toks *T;
} Parser;
/* The token the parser is looking at. */
static Tok *tok_cur(Parser *P) {
    return &P->T->t[P->T->p];
}
/* The token n positions ahead (clamped to the final K_EOF). */
static Tok *tok_peek(Parser *P, int n) {
    int i = P->T->p + n;
    if (i >= P->T->n)
        i = P->T->n - 1;
    return &P->T->t[i];
}
/* Is the current token the operator s? */
static int at_op(Parser *P, const char *s) {
    Tok *t = tok_cur(P);
    return t->k == K_OP && !strcmp(t->s, s);
}
/* Is the current token the identifier s? (keywords are plain identifiers) */
static int at_ident(Parser *P, const char *s) {
    Tok *t = tok_cur(P);
    return t->k == K_ID && !strcmp(t->s, s);
}
/* Consumes the operator s if it is the current token; returns whether it did. */
static int accept_op(Parser *P, const char *s) {
    if (at_op(P, s)) {
        P->T->p++;
        return 1;
    }
    return 0;
}
/* Like accept_op but a missing operator is a compile error. */
static void expect_op(Parser *P, const char *s) {
    if (!accept_op(P, s))
        compile_error(tok_cur(P)->line, "expected '%s' but found '%s'", s, tok_cur(P)->k == K_EOF ? "end of file" : tok_cur(P)->s ? tok_cur(P)->s : "value");
}
/* Consumes and returns an identifier, or fails. */
static char *expect_ident(Parser *P) {
    Tok *t = tok_cur(P);
    if (t->k != K_ID)
        compile_error(t->line, "identifier expected");
    P->T->p++;
    return t->s;
}
static Node *parse_assign(Parser *P);
static Node *parse_comma(Parser *P);

/* Builds a string node from a string token (the literal pieces and the ${...} expressions).
   Each expression piece is lexed and parsed again on its own. */
static Node *parse_string_tok(Parser *P, Tok *t) {
    Node *n = new_node(N_STR, t->line);
    int i;
    n->parts = (StrPart *)xmalloc(sizeof(StrPart) * t->np);
    n->np = t->np;
    for (i = 0; i < t->np; i++) {
        n->parts[i] = t->parts[i];
        if (t->parts[i].isexpr) {
            Toks *sub = (Toks *)xmalloc(sizeof(Toks));
            Parser P2;
            Node *e;
            tokenize(sub, t->parts[i].text, t->parts[i].line);
            if (g_nmac) { /* defines are constants inside ${...} too (a member of the class with the same name hides the define) */
                Macro *ml = (Macro *)xmalloc(sizeof(Macro) * g_nmac);
                int k, nm = 0;
                for (k = 0; k < g_nmac; k++) {
                    int hid = 0, f;
                    if (g_curcls)
                        for (f = 0; f < g_curcls->nf; f++)
                            if (!strcmp(g_curcls->f[f].name, g_mac[k].name))
                                hid = 1;
                    if (!hid)
                        ml[nm++] = g_mac[k];
                }
                if (nm)
                    expand_macros(sub, 0, ml, nm, 0, 0);
                free(ml);
            }
            P2.T = sub;
            e = parse_comma(&P2);
            if (tok_cur(&P2)->k != K_EOF)
                compile_error(tok_cur(&P2)->line, "bad expression inside ${...}");
            free(sub->t);
            free(sub); /* the nodes keep their own copies of every string */
            node_add(n, e);
        }
    }
    (void)P;
    return n;
}

static Node *parse_block_body(Parser *P);
static void parse_params(Parser *P, Method *me) { /* after '(' */
    if (!accept_op(P, ")")) {
        do {
            Param pa;
            pa.def = 0;
            pa.ref = 0;
            pa.type = 0;
            pa.tline = tok_cur(P)->line;
            if (at_ident(P, "var") && tok_peek(P, 1)->k == K_ID) {
                pa.ref = 1;
                P->T->p++;
            } else if (at_ident(P, "var"))
                compile_error(tok_cur(P)->line, "by-reference array parameters (var[]) are not supported by conceptc");
            if (tok_cur(P)->k == K_ID && tok_peek(P, 1)->k == K_ID) {
                pa.type = tok_cur(P)->s;
                P->T->p++;
            } /* type word: number, string, array, delegate, object or a class name; "type name" always has two words, a single word is the name */
            pa.name = expect_ident(P);
            if (accept_op(P, "="))
                pa.def = parse_assign(P);
            me->params = (Param *)realloc(me->params, (me->np + 1) * sizeof(Param));
            me->params[me->np++] = pa;
        } while (accept_op(P, ","));
        expect_op(P, ")");
    }
}
static Node *parse_assign(Parser *P);
/* one call argument; LOG_THIS stands for two: the file name and the line (the interpreter's @filename, @line) */
static void parse_arg(Parser *P, Node *call) {
    Tok *t = tok_cur(P);
    if (t->k == K_ID && !strcmp(t->s, "LOG_THIS")) {
        Node *f = new_node(N_STR, t->line), *l = new_node(N_NUM, t->line);
        const char *b = g_file, *q;
        for (q = g_file; *q; q++)
            if (*q == '/' || *q == '\\')
                b = q + 1;
        f->parts = (StrPart *)xmalloc(sizeof(StrPart));
        f->np = 1;
        f->parts[0].isexpr = 0;
        f->parts[0].text = arena_strdup(b);
        f->parts[0].len = strlen(b);
        f->parts[0].line = t->line;
        l->n = t->line;
        P->T->p++;
        node_add(call, f);
        node_add(call, l);
        return;
    }
    node_add(call, parse_assign(P));
}
/* A string literal node with a single literal part. */
static Node *new_string_node(int line, const char *txt) {
    Node *f = new_node(N_STR, line);
    f->parts = (StrPart *)xmalloc(sizeof(StrPart));
    f->np = 1;
    f->parts[0].isexpr = 0;
    f->parts[0].text = arena_strdup(txt);
    f->parts[0].len = strlen(txt);
    f->parts[0].line = line;
    return f;
}
/* the interpreter's special constants, replaced at compile time: @line @filename @path @class @member @time */
static Node *parse_special(Parser *P, Tok *t) {
    const char *w = t->s + 1, *b = g_file, *q;
    Node *n;
    P->T->p++;
    if (!strcmp(w, "line")) {
        n = new_node(N_NUM, t->line);
        n->n = t->line;
        return n;
    }
    if (!strcmp(w, "time")) {
        n = new_node(N_NUM, t->line);
        n->n = (double)time(0);
        return n;
    }
    if (!strcmp(w, "class"))
        return new_string_node(t->line, g_curcls ? g_curcls->name : "");
    if (!strcmp(w, "member"))
        return new_string_node(t->line, g_curmeth);
    if (!strcmp(w, "filename")) {
        for (q = g_file; *q; q++)
            if (*q == '/' || *q == '\\')
                b = q + 1;
        return new_string_node(t->line, b);
    }
    if (!strcmp(w, "path")) {
        char *c = arena_strdup(g_file), *r;
        for (r = c; *r; r++)
            if (*r == '\\')
                *r = '/';
        return new_string_node(t->line, c);
    }
    compile_error(t->line, "unknown special constant '@%s'", w);
    return 0;
}
/* Literals, names, ( ... ), array literals, new, anonymous functions, and the compile-time constants (@line ...). */
static Node *parse_primary(Parser *P) {
    Tok *t = tok_cur(P);
    Node *n;
    if (t->k == K_ID && t->s[0] == '@')
        return parse_special(P, t);
    if (t->k == K_NUM) {
        P->T->p++;
        n = new_node(N_NUM, t->line);
        n->n = t->n;
        return n;
    }
    if (t->k == K_REGEX) { /* /re/flags is new RegExp("re", flags) */
        P->T->p++;
        n = new_node(N_NEW, t->line);
        n->s = "RegExp";
        node_add(n, new_string_node(t->line, t->s));
        if (t->n != 0) {
            Node *f = new_node(N_NUM, t->line);
            f->n = t->n;
            node_add(n, f);
        }
        return n;
    }
    if (t->k == K_STR) {
        P->T->p++;
        return parse_string_tok(P, t);
    }
    if (t->k == K_OP && !strcmp(t->s, "{")) {
        /* { statements } where a value is expected (f({ ... }), x = { ... }): an anonymous function without parameters, like
           function() { ... } (the interpreter's inline function) */
        Method me;
        memset(&me, 0, sizeof me);
        if (!g_curcls)
            compile_error(t->line, "an anonymous function must be inside a class");
        P->T->p++;
        me.name = format_alloc("__anon_%d", ++g_nanon);
        me.line = t->line;
        me.body = parse_block_body(P);
        g_curcls->m = (Method *)realloc(g_curcls->m, (g_curcls->nm + 1) * sizeof(Method));
        g_curcls->m[g_curcls->nm++] = me;
        n = new_node(N_FUNC, t->line);
        n->s = me.name;
        return n;
    }
    if (t->k == K_ID) {
        if (!strcmp(t->s, "new") && tok_peek(P, 1)->k == K_OP && !strcmp(tok_peek(P, 1)->s, "[")) {
            P->T->p++;
            return parse_primary(P);
        } /* new [] is an array */
        if (!strcmp(t->s, "new")) {
            P->T->p++;
            n = new_node(N_NEW, t->line);
            n->s = expect_ident(P);
            if (accept_op(P, "(")) {
                if (!accept_op(P, ")")) {
                    do
                        parse_arg(P, n);
                    while (accept_op(P, ","));
                    expect_op(P, ")");
                }
            }
            return n;
        }
        if (!strcmp(t->s, "async") && tok_peek(P, 1)->k == K_ID && !strcmp(tok_peek(P, 1)->s, "function")) {
            P->T->p++;
            return parse_primary(P);
        }
        if (!strcmp(t->s, "function") && tok_peek(P, 1)->k == K_OP && !strcmp(tok_peek(P, 1)->s, "(")) {
            /* anonymous function: a hidden method of the class, the value is a delegate bound to this */
            Method me;
            memset(&me, 0, sizeof me);
            if (!g_curcls)
                compile_error(t->line, "an anonymous function must be inside a class");
            P->T->p += 2;
            me.name = format_alloc("__anon_%d", ++g_nanon);
            me.line = t->line;
            parse_params(P, &me);
            expect_op(P, "{");
            me.body = parse_block_body(P);
            g_curcls->m = (Method *)realloc(g_curcls->m, (g_curcls->nm + 1) * sizeof(Method));
            g_curcls->m[g_curcls->nm++] = me;
            n = new_node(N_FUNC, t->line);
            n->s = me.name;
            return n;
        }
        if (!strcmp(t->s, "var") && tok_peek(P, 1)->k == K_ID) { /* (var x = expr): a declaration inside an expression */
            P->T->p++;
            n = new_node(N_ID, t->line);
            n->s = expect_ident(P);
            n->n = 1;
            return n;
        }
        if (!strcmp(t->s, "function"))
            compile_error(t->line, "'%s' is not supported by conceptc", t->s);
        P->T->p++;
        n = new_node(N_ID, t->line);
        n->s = t->s;
        if (!strcmp(t->s, "super")) { /* super(...) calls the constructor of the first parent class */
            if (!g_curcls || !g_curcls->npar)
                compile_error(t->line, "super is used in a class that does not extend another class");
            n->s = g_curcls->par[0];
        }
        return n;
    }
    if (at_op(P, "(")) {
        P->T->p++;
        n = parse_comma(P);
        expect_op(P, ")");
        if (n->k == N_ASG)
            n->n = 1; /* parenthesized: the assignment is intended */
        return n;
    }
    if (at_op(P, "[")) {
        P->T->p++;
        n = new_node(N_ARR, t->line);
        if (!accept_op(P, "]")) {
            do {
                Node *it = new_node(N_PAIR, tok_cur(P)->line);
                if (at_op(P, "]"))
                    break;
                it->b = parse_assign(P);
                if ((accept_op(P, "=>") || accept_op(P, ":"))) {
                    it->a = it->b;
                    it->b = parse_assign(P);
                }
                node_add(n, it);
            } while (accept_op(P, ","));
            expect_op(P, "]");
        }
        return n;
    }
    compile_error(t->line, "unexpected '%s'", t->k == K_EOF ? "end of file" : t->s ? t->s : "value");
    return 0;
}
/* Postfix operators applied in a loop: .member  ->member  [index]  (args)  ++  -- */
static Node *parse_postfix(Parser *P) {
    Node *e = parse_primary(P);
    for (;;) {
        Tok *t = tok_cur(P);
        Node *n;
        if (at_op(P, ".") || at_op(P, "->")) {
            P->T->p++;
            n = new_node(N_MEMBER, t->line);
            n->a = e;
            n->s = expect_ident(P);
            e = n;
        } else if (at_op(P, "[")) {
            P->T->p++;
            n = new_node(N_INDEX, t->line);
            n->a = e;
            n->b = parse_comma(P);
            expect_op(P, "]");
            e = n;
        } else if (at_op(P, "(")) {
            P->T->p++;
            n = new_node(N_CALL, t->line);
            n->a = e;
            if (!accept_op(P, ")")) {
                do
                    parse_arg(P, n);
                while (accept_op(P, ","));
                expect_op(P, ")");
            }
            e = n;
        } else if (at_op(P, "++") || at_op(P, "--")) {
            P->T->p++;
            n = new_node(N_POST, t->line);
            n->s = t->s;
            n->a = e;
            e = n;
        } else if (at_op(P, "::")) {
            if (e->k != N_ID)
                compile_error(t->line, "'::' must follow a class name");
            P->T->p++;
            n = new_node(N_MEMBER, t->line);
            n->a = e;
            n->s = expect_ident(P);
            e = n;
        } else
            break;
    }
    return e;
}
/* Prefix operators: ! - + ~ ++ -- and the keyword operators (new, delete, typeof, classof, length, value, await ...). */
static Node *parse_unary(Parser *P) {
    Tok *t = tok_cur(P);
    Node *n;
    if (t->k == K_OP && (!strcmp(t->s, "!") || !strcmp(t->s, "-") || !strcmp(t->s, "+") || !strcmp(t->s, "~"))) {
        P->T->p++;
        n = new_node(N_UN, t->line);
        n->s = t->s;
        n->a = parse_unary(P);
        return n;
    }
    if (t->k == K_OP && (!strcmp(t->s, "++") || !strcmp(t->s, "--"))) {
        P->T->p++;
        n = new_node(N_PRE, t->line);
        n->s = t->s;
        n->a = parse_unary(P);
        return n;
    }
    if (t->k == K_ID && (!strcmp(t->s, "value") || !strcmp(t->s, "typeof") || !strcmp(t->s, "classof") || !strcmp(t->s, "length") ||
                         !strcmp(t->s, "delete") || !strcmp(t->s, "await"))) {
        /* only a unary operator when an operand follows, not when used as a plain name */
        Tok *nx = tok_peek(P, 1);
        if (!(nx->k == K_OP &&
              (!strcmp(nx->s, "=") || !strcmp(nx->s, ".") || !strcmp(nx->s, ";") || !strcmp(nx->s, ")") || !strcmp(nx->s, ",") || !strcmp(nx->s, "?") || !strcmp(nx->s, ":")))) {
            P->T->p++;
            n = new_node(N_UN, t->line);
            n->s = t->s;
            n->a = parse_unary(P);
            return n;
        }
    }
    return parse_postfix(P);
}
/* Precedence of a binary operator (higher binds tighter); 0 when it is not a binary operator. */
static int binary_precedence(const char *s) {
    if (!strcmp(s, "??"))
        return 1;
    if (!strcmp(s, "||"))
        return 2;
    if (!strcmp(s, "&&"))
        return 3;
    if (!strcmp(s, "|"))
        return 4;
    if (!strcmp(s, "^"))
        return 5;
    if (!strcmp(s, "&"))
        return 6;
    if (!strcmp(s, "==") || !strcmp(s, "!="))
        return 7;
    if (!strcmp(s, "<") || !strcmp(s, "<=") || !strcmp(s, ">") || !strcmp(s, ">="))
        return 8;
    if (!strcmp(s, "<<") || !strcmp(s, ">>"))
        return 9;
    if (!strcmp(s, "+") || !strcmp(s, "-"))
        return 10;
    if (!strcmp(s, "*") || !strcmp(s, "/") || !strcmp(s, "%"))
        return 11;
    return 0;
}
/* Precedence climbing for the binary operators; minp is the lowest precedence still accepted. */
static Node *parse_bin(Parser *P, int minp) {
    Node *l = parse_unary(P);
    for (;;) {
        Tok *t = tok_cur(P);
        int pr;
        Node *n;
        if (t->k != K_OP)
            break;
        pr = binary_precedence(t->s);
        if (!pr || pr < minp)
            break;
        P->T->p++;
        n = new_node(N_BIN, t->line);
        n->s = t->s;
        n->a = l;
        n->b = parse_bin(P, pr + 1);
        l = n;
    }
    return l;
}
/* Is s one of = =& += -= ... <<= >>= ? */
static int is_assign_op(const char *s) {
    static const char *a[] = {"=", "=&", "+=", "-=", "*=", "/=", "%=", "&=", "^=", "|=", "<<=", ">>=", 0};
    int i;
    for (i = 0; a[i]; i++)
        if (!strcmp(s, a[i]))
            return 1;
    return 0;
}
/* Assignment is right associative: target op= value. The target must be a name, member, index or call.
   c ? a : b sits between the two levels, as in the interpreter: the condition goes back to the last assignment or comma,
   the last part runs to the end of the expression (so it may be an assignment or another ?:). */
static Node *parse_assign(Parser *P) {
    Node *l = parse_bin(P, 1);
    Tok *t = tok_cur(P);
    if (at_op(P, "?")) {
        Node *n = new_node(N_COND, t->line);
        P->T->p++;
        n->a = l;
        n->b = parse_assign(P);
        expect_op(P, ":");
        ((NodeX *)n)->c = parse_assign(P);
        return n;
    }
    if (t->k == K_OP && is_assign_op(t->s)) {
        Node *n;
        if (l->k != N_ID && l->k != N_MEMBER && l->k != N_INDEX && l->k != N_CALL)
            compile_error(t->line, "invalid assignment target");
        P->T->p++;
        n = new_node(N_ASG, t->line);
        n->s = t->s;
        n->a = l;
        n->b = parse_assign(P);
        return n;
    }
    return l;
}
/* The comma operator: the loosest expression level (a, b evaluates a, then b). */
static Node *parse_comma(Parser *P) {
    Node *e = parse_assign(P);
    while (at_op(P, ",")) {
        Node *n = new_node(N_COMMA, tok_cur(P)->line);
        P->T->p++;
        n->a = e;
        n->b = parse_assign(P);
        e = n;
    }
    return e;
}

static Node *parse_stmt(Parser *P);
/* `pragma ...` must start a line and takes the whole line (no ';'). The compiler emits and registers every class, so `pragma used`
   (the class is created by a module, e.g. UnBinarizeObject) needs no special handling: the class is always kept. */
static int at_pragma(Parser *P) {
    Tok *t = tok_cur(P);
    return t->k == K_ID && !strcmp(t->s, "pragma") && (P->T->p == 0 || P->T->t[P->T->p - 1].line < t->line);
}
/* A '#pragma' line: used, warnings on|off, ... (unknown pragmas are ignored). */
static void parse_pragma(Parser *P, Class *c) {
    int line = tok_cur(P)->line;
    Tok *a;
    P->T->p++;
    a = tok_cur(P);
    if (a->k == K_ID && a->line == line) {
        if (!strcmp(a->s, "used")) {
            if (c)
                c->used = 1;
        } else if (!strcmp(a->s, "warnings")) {
            Tok *b = tok_peek(P, 1);
            if (b->k == K_ID && b->line == line && !strcmp(b->s, "on"))
                record_warning_pragma(g_file, line, 1);
            else if (b->k == K_ID && b->line == line && !strcmp(b->s, "off"))
                record_warning_pragma(g_file, line, 0);
            else
                report_warning(g_file, line, 10006, "Unexpected pragma parameter '%s'", b->k == K_ID && b->line == line ? b->s : "");
        } else if (strcmp(a->s, "exceptions") && strcmp(a->s, "implicit") && strcmp(a->s, "strict"))
            report_warning(g_file, line, 10005, "Unknown pragma '%s'", a->s);
    }
    while (tok_cur(P)->k != K_EOF && tok_cur(P)->line == line)
        P->T->p++;
}
/* Statements up to the closing '}' (the opening '{' is already consumed). */
static Node *parse_block_body(Parser *P) {
    Node *b = new_node(S_BLOCK, tok_cur(P)->line);
    while (!at_op(P, "}")) {
        if (tok_cur(P)->k == K_EOF)
            compile_error(tok_cur(P)->line, "missing '}'");
        node_add(b, parse_stmt(P));
    }
    expect_op(P, "}");
    return b;
}
/* var a = 1, b, c[10]; one S_VAR node with a child per declared name. */
static Node *parse_var(Parser *P) {
    Node *v = new_node(S_VAR, tok_cur(P)->line);
    int isarr = 0;
    P->T->p++; /* var */
    if (at_op(P, "[") && tok_peek(P, 1)->k == K_OP && !strcmp(tok_peek(P, 1)->s, "]")) {
        P->T->p += 2;
        isarr = 1;
    }
    do {
        Node *it = new_node(N_PAIR, tok_cur(P)->line);
        it->s = expect_ident(P);
        if (accept_op(P, "=") || accept_op(P, "=&"))
            it->a = parse_assign(P); /* =& is = that operator= cannot override */
        else if (isarr)
            it->a = new_node(N_ARR, it->line);
        node_add(v, it);
    } while (accept_op(P, ","));
    return v;
}
/* One statement: block, if, while, do, for, switch, try, return, break, continue, echo, throw, var, or an expression. */
static Node *parse_stmt(Parser *P) {
    Tok *t = tok_cur(P);
    Node *n;
    if (t->k == K_OP && !strcmp(t->s, "{")) {
        P->T->p++;
        return parse_block_body(P);
    }
    if (t->k == K_OP && !strcmp(t->s, ";")) {
        P->T->p++;
        n = new_node(S_BLOCK, t->line);
        n->n = 1; /* a lone ';' */
        return n;
    }
    if (at_pragma(P)) {
        parse_pragma(P, g_curcls);
        return new_node(S_BLOCK, t->line);
    }
    if (t->k == K_ID) {
        const char *w = t->s;
        if (!strcmp(w, "var")) {
            n = parse_var(P);
            expect_op(P, ";");
            return n;
        }
        if (!strcmp(w, "if")) {
            P->T->p++;
            n = new_node(S_IF, t->line);
            expect_op(P, "(");
            n->a = parse_comma(P);
            expect_op(P, ")");
            n->b = parse_stmt(P);
            if (at_ident(P, "else")) {
                P->T->p++;
                ((NodeX *)n)->c = parse_stmt(P);
            }
            return n;
        }
        if (!strcmp(w, "while")) {
            P->T->p++;
            n = new_node(S_WHILE, t->line);
            expect_op(P, "(");
            n->a = parse_comma(P);
            expect_op(P, ")");
            n->b = parse_stmt(P);
            return n;
        }
        if (!strcmp(w, "do")) {
            P->T->p++;
            n = new_node(S_DO, t->line);
            n->a = parse_stmt(P);
            if (!at_ident(P, "while"))
                compile_error(tok_cur(P)->line, "'while' expected after do-body");
            P->T->p++;
            expect_op(P, "(");
            n->b = parse_comma(P);
            expect_op(P, ")");
            accept_op(P, ";");
            return n;
        }
        if (!strcmp(w, "for")) {
            P->T->p++;
            n = new_node(S_FOR, t->line);
            expect_op(P, "(");
            if (!at_op(P, ";")) {
                if (at_ident(P, "var"))
                    n->a = parse_var(P);
                else {
                    Node *e = new_node(S_EXPR, tok_cur(P)->line);
                    e->a = parse_comma(P);
                    n->a = e;
                }
            }
            expect_op(P, ";");
            if (!at_op(P, ";"))
                n->b = parse_comma(P);
            expect_op(P, ";");
            if (!at_op(P, ")"))
                ((NodeX *)n)->c = parse_comma(P);
            expect_op(P, ")");
            ((NodeX *)n)->d = parse_stmt(P);
            return n;
        }
        if (!strcmp(w, "return")) {
            P->T->p++;
            n = new_node(S_RET, t->line);
            if (!at_op(P, ";"))
                n->a = parse_comma(P);
            expect_op(P, ";");
            return n;
        }
        if (!strcmp(w, "break")) {
            P->T->p++;
            expect_op(P, ";");
            return new_node(S_BRK, t->line);
        }
        if (!strcmp(w, "continue")) {
            P->T->p++;
            expect_op(P, ";");
            return new_node(S_CONT, t->line);
        }
        if (!strcmp(w, "echo")) {
            P->T->p++;
            n = new_node(S_ECHO, t->line);
            node_add(n, parse_assign(P));
            if (at_op(P, ",")) compile_error(tok_cur(P)->line, "echo takes a single expression; join values with +");
            expect_op(P, ";");
            return n;
        }
        if (!strcmp(w, "throw")) {
            P->T->p++;
            n = new_node(S_THROW, t->line);
            n->a = parse_comma(P);
            expect_op(P, ";");
            return n;
        }
        if (!strcmp(w, "try")) {
            P->T->p++;
            n = new_node(S_TRY, t->line);
            n->a = parse_stmt(P);
            if (!at_ident(P, "catch"))
                compile_error(tok_cur(P)->line, "'catch' expected after the try block");
            P->T->p++;
            expect_op(P, "(");
            if (at_ident(P, "var"))
                P->T->p++;
            n->s = expect_ident(P);
            expect_op(P, ")");
            n->b = parse_stmt(P);
            return n;
        }
        if (!strcmp(w, "switch")) {
            P->T->p++;
            n = new_node(S_SWITCH, t->line);
            expect_op(P, "(");
            n->a = parse_comma(P);
            expect_op(P, ")");
            expect_op(P, "{");
            while (!at_op(P, "}")) {
                Node *it = new_node(N_PAIR, tok_cur(P)->line), *blk;
                if (at_ident(P, "case")) {
                    P->T->p++;
                    it->a = parse_assign(P);
                } else if (at_ident(P, "default")) {
                    P->T->p++;
                    it->n = 1;
                } else
                    compile_error(tok_cur(P)->line, "'case' or 'default' expected in switch");
                expect_op(P, ":");
                blk = new_node(S_BLOCK, it->line);
                while (!at_op(P, "}") && !at_ident(P, "case") && !at_ident(P, "default")) {
                    if (tok_cur(P)->k == K_EOF)
                        compile_error(n->line, "missing '}' at the end of switch");
                    node_add(blk, parse_stmt(P));
                }
                it->b = blk;
                node_add(n, it);
            }
            expect_op(P, "}");
            return n;
        }
        if (!strcmp(w, "catch") || !strcmp(w, "foreach") || !strcmp(w, "class") || !strcmp(w, "static") || !strcmp(w, "private") ||
            !strcmp(w, "public"))
            compile_error(t->line, "'%s' is not supported here by conceptc", w);
    }
    n = new_node(S_EXPR, t->line);
    n->a = parse_comma(P);
    expect_op(P, ";");
    return n;
}

/* operator overloading: the operator members of a class are methods named __op_<MNEMONIC>; the order is the one of the OV_ enum of the runtime */
typedef struct {
    const char *sym, *mn;
} OperatorDef;
static const OperatorDef OVD[] = {{"=", "ASG"},  {"+=", "ASU"}, {"-=", "ADI"},  {"*=", "AMU"},  {"/=", "ADV"}, {"%=", "ARE"}, {"&=", "AAN"},
                            {"^=", "AXO"}, {"|=", "AOR"}, {"<<=", "ASL"}, {">>=", "ASR"}, {"[]", "IDX"}, {"!", "NOT"},  {"~", "COM"},
                            {"++", "INC"}, {"--", "DEC"}, {"+", "SUM"},   {"-", "DIF"},   {"*", "MUL"},  {"/", "DIV"},  {"%", "REM"},
                            {"<<", "SHL"}, {">>", "SHR"}, {"<", "LES"},   {"<=", "LEQ"},  {">", "GRE"},  {">=", "GEQ"}, {"==", "EQU"},
                            {"!=", "NEQ"}, {"&", "AND"},  {"^", "XOR"},   {"|", "OR"},    {"&&", "BAN"}, {"||", "BOR"}};
#define NOVD ((int)(sizeof OVD / sizeof OVD[0]))
#define OVIDX_ASG 0
static int g_ovhas[40]; /* some class defines this operator */
static int overload_by_symbol(const char *sym) {
    int i;
    for (i = 0; i < NOVD; i++)
        if (!strcmp(OVD[i].sym, sym))
            return i;
    return -1;
}
/* Does some class define the operator sym? */
static int operator_is_overloaded(const char *sym) {
    int i = overload_by_symbol(sym);
    return i >= 0 && g_ovhas[i];
}
/* Index of the overloadable operator whose method is called mn (e.g. 'operator+'), or -1. */
static int overload_by_method_name(const char *mn) {
    int i;
    for (i = 0; i < NOVD; i++)
        if (!strcmp(OVD[i].mn, mn))
            return i;
    return -1;
}
/* class Name [extends A, B] { members }: fields (with initializers), methods (with typed/default/var
   parameters, static), constructor, finalize, properties (get/set), operator overloads and delegates. */
static void parse_class(Parser *P) {
    Tok *t = tok_cur(P);
    Class *c;
    int i, is_static = 0;
    P->T->p++; /* class */
    g_cls = (Class *)realloc(g_cls, (g_ncls + 1) * sizeof(Class));
    c = &g_cls[g_ncls++];
    memset(c, 0, sizeof *c);
    g_curcls = c;
    c->bi = g_inbuiltin;
    c->file = arena_strdup(g_file);
    c->name = expect_ident(P);
    c->line = t->line;
    c->ctor = -1;
    for (i = 0; i < g_ncls - 1; i++)
        if (!strcmp(g_cls[i].name, c->name))
            compile_error(t->line, "class %s is defined twice", c->name);
    while (at_ident(P, "extends")) { /* extends A extends B extends C */
        const char *pn;
        P->T->p++;
        pn = expect_ident(P);
        c->par = (char **)realloc(c->par, (c->npar + 1) * sizeof(char *));
        c->par[c->npar++] = arena_strdup(pn);
    }
    expect_op(P, "{");
    while (!at_op(P, "}")) {
        Tok *m = tok_cur(P);
        if (m->k == K_EOF)
            compile_error(m->line, "missing '}' at the end of class %s", c->name);
        if (at_pragma(P)) {
            parse_pragma(P, c);
            continue;
        }
        if (m->k == K_OP && !strcmp(m->s, ";")) {
            P->T->p++;
            continue;
        } /* an empty member: var x;; function F() {}; */
        if (m->k != K_ID)
            compile_error(m->line, "member declaration expected");
        if (!strcmp(m->s, "override") && tok_peek(P, 1)->k == K_ID && tok_peek(P, 2)->k == K_OP &&
            !strcmp(tok_peek(P, 2)->s, ";")) { /* override Name;  deletes the member from the class definition */
            const char *on = tok_peek(P, 1)->s;
            int a, b2;
            P->T->p += 3;
            c->ovr = (char **)realloc(c->ovr, (c->novr + 1) * sizeof(char *));
            c->ovr[c->novr++] = arena_strdup(on); /* (the inherited ones are dropped when the parents are merged) */
            for (a = 0; a < c->nm; a++)
                if (!strcmp(c->m[a].name, on) && strcmp(on, c->name)) {
                    for (b2 = a; b2 + 1 < c->nm; b2++)
                        c->m[b2] = c->m[b2 + 1];
                    c->nm--;
                    if (c->ctor > a)
                        c->ctor--;
                    a--;
                }
            for (a = 0; a < c->nf; a++)
                if (!strcmp(c->f[a].name, on)) {
                    for (b2 = a; b2 + 1 < c->nf; b2++)
                        c->f[b2] = c->f[b2 + 1];
                    c->nf--;
                    a--;
                }
            for (a = 0; a < c->npr; a++)
                if (!strcmp(c->pr[a].name, on)) {
                    for (b2 = a; b2 + 1 < c->npr; b2++)
                        c->pr[b2] = c->pr[b2 + 1];
                    c->npr--;
                    a--;
                }
            continue;
        }
        if (!strcmp(m->s, "public") || !strcmp(m->s, "private") || !strcmp(m->s, "protected") || !strcmp(m->s, "override") ||
            !strcmp(m->s, "function")) {
            P->T->p++;
            continue;
        }
        if (!strcmp(m->s, "operator")) {
            Method me;
            char sym[8];
            int oi;
            Tok *o;
            memset(&me, 0, sizeof me);
            me.line = m->line;
            is_static = 0;
            P->T->p++;
            o = tok_cur(P);
            if (o->k != K_OP)
                compile_error(o->line, "an operator symbol is expected after 'operator'");
            snprintf(sym, sizeof sym, "%s", o->s);
            P->T->p++;
            if (!strcmp(sym, "[")) {
                expect_op(P, "]");
                strcpy(sym, "[]");
            }
            oi = overload_by_symbol(sym);
            if (oi < 0)
                compile_error(o->line, "operator %s cannot be overloaded", sym);
            me.name = format_alloc("__op_%s", OVD[oi].mn);
            expect_op(P, "(");
            parse_params(P, &me);
            expect_op(P, "{");
            g_curmeth = me.name;
            me.body = parse_block_body(P);
            g_curmeth = "";
            {
                int j;
                for (j = 0; j < c->nm; j++)
                    if (!strcmp(c->m[j].name, me.name))
                        compile_error(me.line, "operator %s is defined twice in %s", sym, c->name);
            }
            c->m = (Method *)realloc(c->m, (c->nm + 1) * sizeof(Method));
            c->m[c->nm++] = me;
            g_ovhas[oi] = 1;
            continue;
        }
        if (!strcmp(m->s, "property")) {
            Prop pr;
            memset(&pr, 0, sizeof pr);
            pr.line = m->line;
            P->T->p++;
            pr.name = expect_ident(P);
            expect_op(P, "{");
            while (!at_op(P, "}")) {
                const char *w = expect_ident(P);
                if (!strcmp(w, "get"))
                    pr.get = expect_ident(P);
                else if (!strcmp(w, "set"))
                    pr.set = expect_ident(P);
                else
                    compile_error(m->line, "'get' or 'set' expected in property %s", pr.name);
                if (!accept_op(P, ","))
                    accept_op(P, ";");
            }
            expect_op(P, "}");
            accept_op(P, ";"); /* the ; after a property is optional */
            if (!pr.get && !pr.set)
                compile_error(m->line, "property %s needs a getter or a setter", pr.name);
            c->pr = (Prop *)realloc(c->pr, (c->npr + 1) * sizeof(Prop));
            c->pr[c->npr++] = pr;
            continue;
        }
        if (!strcmp(m->s, "static")) {
            if (tok_peek(P, 1)->k == K_ID && !strcmp(tok_peek(P, 1)->s, "var"))
                compile_error(m->line, "static variables are not supported by conceptc");
            P->T->p++;
            is_static = 1;
            continue;
        }
        if (!strcmp(m->s, "async")) {
            P->T->p++;
            continue;
        } /* async is optional: a function that uses await is async anyway */
        if (!strcmp(m->s, "event") || !strcmp(m->s, "triggers"))
            compile_error(m->line, "'%s' members are not supported by conceptc", m->s);
        if (!strcmp(m->s, "var")) {
            int isarr = 0;
            P->T->p++;
            if (at_op(P, "[") && tok_peek(P, 1)->k == K_OP && !strcmp(tok_peek(P, 1)->s, "]")) {
                P->T->p += 2;
                isarr = 1;
            }
            do {
                Field f;
                f.name = expect_ident(P);
                f.init = 0;
                if (accept_op(P, "="))
                    f.init = parse_assign(P);
                else if (isarr)
                    f.init = new_node(N_ARR, m->line);
                c->f = (Field *)realloc(c->f, (c->nf + 1) * sizeof(Field));
                c->f[c->nf++] = f;
            } while (accept_op(P, ","));
            expect_op(P, ";");
            continue;
        }
        { /* method */
            Method me;
            memset(&me, 0, sizeof me);
            me.name = expect_ident(P);
            me.line = m->line;
            me.st = is_static;
            is_static = 0;
            expect_op(P, "(");
            parse_params(P, &me);
            if (at_op(P, ";")) {
                P->T->p++;
                me.body = new_node(S_BLOCK, me.line);
            } /* "function F();" is an empty function */
            else {
                expect_op(P, "{");
                g_curmeth = me.name;
                me.body = parse_block_body(P);
                g_curmeth = "";
            }
            c->m = (Method *)realloc(c->m, (c->nm + 1) * sizeof(Method));
            c->m[c->nm++] = me;
            {
                int j;
                for (j = 0; j < c->nm - 1; j++)
                    if (!strcmp(c->m[j].name, me.name))
                        compile_error(me.line, "method %s is defined twice in %s", me.name, c->name);
            }
            if (!strcmp(me.name, c->name))
                c->ctor = c->nm - 1;
        }
    }
    expect_op(P, "}");
    g_curcls = 0;
}
typedef struct {
    char *name;
    Node *val;
} Const;
static Const *g_const;
static int g_nconst;
/* ---- imports, includes and constants ---- */
/* The value of a built-in or user 'define' constant, or NULL. */
static Node *find_constant(const char *s) {
    int i;
    for (i = 0; i < g_nconst; i++)
        if (!strcmp(g_const[i].name, s))
            return g_const[i].val;
    return 0;
}
/* imported binary modules (import X): names, and whether each one is optional */
static char **g_mods;
static int *g_modopt;
static int g_nmods;
static int g_native_used;          /* the program needs the native module layer */
static const char *g_modpath = ""; /* --module-path */
static void add_module(const char *name, int optional) {
    int i;
    for (i = 0; i < g_nmods; i++)
        if (!strcmp(g_mods[i], name))
            return;
    g_mods = (char **)realloc(g_mods, (g_nmods + 1) * sizeof(char *));
    g_modopt = (int *)realloc(g_modopt, (g_nmods + 1) * sizeof(int));
    g_mods[g_nmods] = arena_strdup(name);
    g_modopt[g_nmods++] = optional;
    if (!optional)
        g_native_used = 1;
}
/* Reads a.b.c starting at token offset 'off' on the current line and returns it as one string. */
static const char *parse_dotted_name(Parser *P, int off) {
    Buf b = {0, 0, 0};
    int i = off;
    while (tok_peek(P, i)->k == K_ID || (tok_peek(P, i)->k == K_OP && !strcmp(tok_peek(P, i)->s, "."))) {
        if (tok_peek(P, i)->line != P->T->t[P->T->p].line)
            break;
        buf_puts(&b, tok_peek(P, i)->s);
        i++;
    }
    return b.p ? b.p : "";
}
/* ---- include ---- */
static const char *g_incpath = ""; /* --include-path */
static char **g_incdone;
static int g_nincdone;
/* Reads a whole file into memory; NULL if it cannot be opened. */
static char *read_file_or_null(const char *path) {
    FILE *f = fopen(path, "rb");
    long n;
    char *b;
    if (!f)
        return 0;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    b = (char *)xmalloc((size_t)n + 1);
    if (fread(b, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        return 0;
    }
    fclose(f);
    if (n >= 3 && (unsigned char)b[0] == 0xEF && (unsigned char)b[1] == 0xBB && (unsigned char)b[2] == 0xBF)
        memmove(b, b + 3, (size_t)n - 2);
    return b;
}
/* collapses "." and ".." components so that the same file always has the same name */
static char *normalize_path(const char *in) {
    char *r = arena_strdup(in), *seg[256];
    int n = 0, abs_, i;
    char *p, *o;
    Buf b = {0, 0, 0};
    for (p = r; *p; p++)
        if (*p == '\\')
            *p = '/';
    abs_ = r[0] == '/';
    for (p = r;;) {
        char *e = strchr(p, '/');
        if (e)
            *e = 0;
        if (!*p || !strcmp(p, ".")) {
        } else if (!strcmp(p, "..") && n > 0 && strcmp(seg[n - 1], ".."))
            n--;
        else if (n < 256)
            seg[n++] = p;
        if (!e)
            break;
        p = e + 1;
    }
    if (abs_)
        buf_puts(&b, "/");
    for (i = 0; i < n; i++) {
        if (i)
            buf_puts(&b, "/");
        buf_puts(&b, seg[i]);
    }
    o = b.p ? b.p : arena_strdup("");
    return o;
}
static void parse_program(Parser *P);
/* The key that identifies a file for "every file is included once": its canonical absolute path, so that the same file reached
   by two different paths (relative to the including file, through the include path, or from the current directory) is
   recognised. Windows paths are compared case-insensitively. */
#ifdef _WIN32
char *__cdecl _fullpath(char *, const char *, size_t);
#else
char *realpath(const char *, char *);
#endif
static char *file_key(const char *path) {
    char buf[4096], *r = 0;
#ifdef _WIN32
    if (_fullpath(buf, path, sizeof buf)) {
        char *p;
        for (p = buf; *p; p++)
            *p = *p == '\\' ? '/' : (char)tolower((unsigned char)*p);
        r = buf;
    }
#else
    r = realpath(path, buf);
#endif
    return r ? arena_strdup(r) : normalize_path(path);
}
/* the file named by an include line: relative to the including file, then the include path, then the current directory */
static void include_file(const char *name, int line) {
    char *dirs[64];
    int nd = 0, i, j;
    char *src = 0, *path = 0;
    const char *env = getenv("CONCEPT_INCLUDE_PATH");
    const char *b = g_file, *q;
    char *own = 0, *list;
    char sep = ';';
#ifndef _WIN32
    sep = ':';
#endif
    for (q = g_file; *q; q++)
        if (*q == '/' || *q == '\\')
            b = q + 1;
    own = arena_strndup(g_file, (size_t)(b - g_file));
    dirs[nd++] = own;
    list = format_alloc("%s%c%s", g_incpath, sep, env ? env : "");
    for (q = list; *q && nd < 62;) {
        const char *e = strchr(q, sep);
        size_t n = e ? (size_t)(e - q) : strlen(q);
        if (n) {
            char *d = arena_strndup(q, n);
            dirs[nd++] = (d[n - 1] == '/' || d[n - 1] == '\\') ? d : format_alloc("%s/", d);
        }
        q += n + (e ? 1 : 0);
    }
    dirs[nd++] = "";
    for (i = 0; i < nd && !src; i++) {
        path = format_alloc("%s%s", dirs[i], name);
        src = read_file_or_null(path);
        if (!src && !strchr(name, '.')) {
            path = format_alloc("%s%s.con", dirs[i], name);
            src = read_file_or_null(path);
        }
    }
    if (!src)
        compile_error(line, "cannot find the included file '%s'", name);
    path = normalize_path(path);
    {
        char *key = file_key(path);
        for (j = 0; j < g_nincdone; j++)
            if (!strcmp(g_incdone[j], key))
                return; /* every file is included once */
        g_incdone = (char **)realloc(g_incdone, (g_nincdone + 1) * sizeof(char *));
        g_incdone[g_nincdone++] = key;
    }
    {
        Toks T;
        Parser P2;
        const char *saved = g_file;
        Class *sc = g_curcls;
        buf_puts(&g_inctext, src);
        buf_puts(&g_inctext, "\n");
        memset(&T, 0, sizeof T);
        g_file = path;
        tokenize(&T, src, 1);
        P2.T = &T;
        expand_macros(&T, 0, g_mac, g_nmac, 0, 0);
        g_curcls = 0;
        parse_program(&P2);
        g_file = saved;
        g_curcls = sc;
        free(T.t);
        free(src); /* nothing points into the tokens or the text (the text is kept in g_inctext) */
    }
}

/* text macros (define) */
/* A define is a constant, so a variable (member, local or parameter) of the same name hides it inside its class:
   "define UNDERLINE 86" does not touch "private var UNDERLINE;" nor UNDERLINE = 3; in a class that declares that variable.
   noexp[i] is set for the tokens that must not be expanded. */
static int tok_text_is(Toks *T, int i, const char *s) {
    return i >= 0 && i < T->n && T->t[i].s && T->t[i].s[0] == s[0] && (T->t[i].k == K_ID || T->t[i].k == K_OP) && !strcmp(T->t[i].s, s);
}
/* Is token i an identifier? */
static int tok_is_ident_at(Toks *T, int i) {
    return i >= 0 && i < T->n && T->t[i].k == K_ID && T->t[i].s;
}
/* For every class body, marks the tokens where a macro must NOT be expanded because the name is
   declared there as a member (field, method, parameter ...) of the class itself. */
static void compute_noexpand_flags(Toks *T, Macro *ms, int n, char *noexp) {
    int i, j, k;
    for (i = 0; i < T->n; i++) {
        int depth, end;
        char **names = 0;
        int nn = 0;
        if (!(tok_text_is(T, i, "class") && T->t[i].k == K_ID && tok_is_ident_at(T, i + 1)))
            continue;
        j = i + 2;
        while (j < T->n && !tok_text_is(T, j, "{"))
            j++;
        if (j >= T->n)
            break;
        depth = 0;
        end = j;
        for (k = j; k < T->n; k++) {
            if (tok_text_is(T, k, "{") && T->t[k].k == K_OP)
                depth++;
            else if (tok_text_is(T, k, "}") && T->t[k].k == K_OP && --depth == 0) {
                end = k;
                break;
            }
            end = k;
        }
        /* declared names: var a, b = 1, c;   and the parameters of  name ( a, var b = 1 ) { */
        {
            int bd = 0;
            for (k = j; k <= end; k++) {
                int p, d2;
                if (T->t[k].k == K_OP && tok_text_is(T, k, "{"))
                    bd++;
                else if (T->t[k].k == K_OP && tok_text_is(T, k, "}"))
                    bd--;
                if (tok_text_is(T, k, "var") && T->t[k].k == K_ID) {
                    p = k + 1;
                    if (tok_text_is(T, p, "[") && tok_text_is(T, p + 1, "]"))
                        p += 2;
                    d2 = 0;
                    /* 'var' written inside an argument list, as in Read(var buf, SIZE), declares only the one name after it: the
                       following arguments are ordinary expressions (they may be constants). Only a statement ('var a, b;') or the
                       init part of a for loop may declare several names. */
                    int one = k > 0 && (tok_text_is(T, k - 1, ",") || (tok_text_is(T, k - 1, "(") && !(k > 1 && tok_text_is(T, k - 2, "for"))));
                    while (p <= end) {
                        if (tok_is_ident_at(T, p) && (p == k + 1 || (!one && (tok_text_is(T, p - 1, "]") || (d2 == 0 && tok_text_is(T, p - 1, ",")))))) {
                            names = (char **)realloc(names, (nn + 1) * sizeof(char *));
                            names[nn++] = T->t[p].s;
                        }
                        if (tok_text_is(T, p, "(") || tok_text_is(T, p, "[") || tok_text_is(T, p, "{"))
                            d2++;
                        else if (tok_text_is(T, p, ")") || tok_text_is(T, p, "]") || tok_text_is(T, p, "}")) {
                            if (d2 == 0)
                                break;
                            d2--;
                        } else if (tok_text_is(T, p, ";") && d2 == 0)
                            break;
                        p++;
                    }
                } else if (bd == 1 && tok_is_ident_at(T, k) && tok_text_is(T, k + 1, "(") && !tok_text_is(T, k, "if") && !tok_text_is(T, k, "while") &&
                           !tok_text_is(T, k, "for") && !tok_text_is(T, k, "switch") && !tok_text_is(T, k, "catch") && !tok_text_is(T, k, "return")) {
                    int q = k + 2, d3 = 0, e2;
                    while (q <= end && !(d3 == 0 && tok_text_is(T, q, ")"))) {
                        if (tok_text_is(T, q, "("))
                            d3++;
                        else if (tok_text_is(T, q, ")"))
                            d3--;
                        q++;
                    }
                    e2 = q + 1;
                    if (q <= end && (tok_text_is(T, e2, "{") || tok_text_is(T, e2, ";"))) { /* a function declaration: its parameters */
                        int r = k + 2;
                        d3 = 0;
                        for (; r < q; r++) {
                            if (tok_text_is(T, r, "(") || tok_text_is(T, r, "["))
                                d3++;
                            else if (tok_text_is(T, r, ")") || tok_text_is(T, r, "]"))
                                d3--;
                            else if (d3 == 0 && tok_is_ident_at(T, r) && !tok_text_is(T, r, "var") &&
                                     (tok_text_is(T, r - 1, "(") || tok_text_is(T, r - 1, ",") || tok_text_is(T, r - 1, "var") || tok_text_is(T, r - 1, "]")) &&
                                     !tok_text_is(T, r + 1, "(") && !tok_text_is(T, r + 1, ".")) {
                                names = (char **)realloc(names, (nn + 1) * sizeof(char *));
                                names[nn++] = T->t[r].s;
                            }
                        }
                    }
                }
            }
        }
        for (k = j; k <= end && nn; k++)
            if (tok_is_ident_at(T, k)) {
                int a;
                for (a = 0; a < nn; a++)
                    if (names[a] == T->t[k].s) {
                        noexp[k] = 1;
                        break;
                    }
            }
        free(names);
        i = end;
    }
    (void)ms;
    (void)n;
}

/* replaces the identifiers of T[from..] named like one of the n macros by their bodies. (extra/nextra: unused) */
/* the macro names of one expand_toks call: a hash table (a linear scan with a first-character test for a few macros) */
typedef struct {
    int *tab;
    unsigned mask;
    Macro *ms;
    int n;
    int own;
} MacroTable; /* tab: index + 1 into ms, keyed by the (interned) name */
/* ---- macros: 'define' expansion ---- */
static unsigned name_hash(const char *s) {
    return (unsigned)(((size_t)s >> 3) * 2654435761u);
} /* names are interned: the address is the key */
static void mactab_fill(int *tab, unsigned mask, Macro *ms, int n) {
    int j;
    for (j = 0; j < n; j++) {
        unsigned h = name_hash(ms[j].name) & mask;
        while (tab[h] && ms[tab[h] - 1].name != ms[j].name)
            h = (h + 1) & mask;
        if (!tab[h])
            tab[h] = j + 1;
    } /* the first of equal names wins */
}
/* the index of g_mac itself, kept up to date as macros are added; any other change of g_mac drops it */
static int *g_mh;
static unsigned g_mhmask;
static int g_mhcount, g_mhvalid;
/* Rebuilds the hash index of g_mac. */
static void macro_index_rebuild(void) {
    unsigned cap = 64;
    while (cap < (unsigned)g_nmac * 2 + 2)
        cap <<= 1;
    free(g_mh);
    g_mhmask = cap - 1;
    g_mh = (int *)calloc(cap, sizeof(int));
    mactab_fill(g_mh, g_mhmask, g_mac, g_nmac);
    g_mhcount = g_nmac;
    g_mhvalid = 1;
}
/* Makes sure the index of g_mac matches g_mac. */
static void macro_index_ensure(void) {
    if (!g_mhvalid || g_mhcount != g_nmac)
        macro_index_rebuild();
}
static void macro_index_pushed(void) { /* g_mac[g_nmac - 1] was just added */
    if (!g_mhvalid || g_mhcount != g_nmac - 1)
        return;
    if ((unsigned)g_nmac * 2 + 2 > g_mhmask) {
        g_mhvalid = 0;
        return;
    }
    {
        unsigned h = name_hash(g_mac[g_nmac - 1].name) & g_mhmask;
        while (g_mh[h] && g_mac[g_mh[h] - 1].name != g_mac[g_nmac - 1].name)
            h = (h + 1) & g_mhmask;
        if (!g_mh[h])
            g_mh[h] = g_nmac;
    }
    g_mhcount = g_nmac;
}
static int mh_lookup(const char *name) { /* index in g_mac or -1 */
    unsigned h;
    macro_index_ensure();
    for (h = name_hash(name) & g_mhmask; g_mh[h]; h = (h + 1) & g_mhmask)
        if (g_mac[g_mh[h] - 1].name == name)
            return g_mh[h] - 1;
    return -1;
}
/* Prepares a macro lookup table (small sets are searched linearly; for g_mac the shared index is reused). */
static void mactab_init(MacroTable *m, Macro *ms, int n) {
    m->ms = ms;
    m->n = n;
    m->tab = 0;
    m->mask = 0;
    m->own = 0;
    if (n <= 4)
        return;
    if (ms == g_mac && n == g_nmac) {
        macro_index_ensure();
        m->tab = g_mh;
        m->mask = g_mhmask;
        return;
    }
    {
        unsigned cap = 16;
        while (cap < (unsigned)n * 2)
            cap <<= 1;
        m->mask = cap - 1;
        m->tab = (int *)calloc(cap, sizeof(int));
        m->own = 1;
    }
    mactab_fill(m->tab, m->mask, ms, n);
}
/* The macro called s (names are interned, so == is enough), or NULL. */
static Macro *mactab_find(MacroTable *m, const char *s) {
    int j;
    if (m->tab) {
        unsigned h = name_hash(s) & m->mask;
        while (m->tab[h]) {
            if (m->ms[m->tab[h] - 1].name == s)
                return &m->ms[m->tab[h] - 1];
            h = (h + 1) & m->mask;
        }
        return 0;
    }
    for (j = 0; j < m->n; j++)
        if (m->ms[j].name == s)
            return &m->ms[j];
    return 0;
}
/* Expands 'define' macros in the tokens from index 'from' to the end, up to 8 passes (a macro may expand to another).
   Handles macros with parameters, rest-of-line comment macros (marker token \001LC) and never expands inside
   the places listed by compute_noexpand_flags. */
static void expand_macros(Toks *T, int from, Macro *ms, int n, Macro *extra, int nextra) {
    int pass, i, j, changed;
    MacroTable mt;
    (void)extra; /* nextra != 0: keep the line-comment markers (a define body) */
    if (!n && !0)
        return;
    mactab_init(&mt, ms, n);
    for (pass = 0; pass < 8; pass++) {
        Toks O;
        char *noexp = 0;
        int started = 0, any = 0, ri[2] = {-1, -1};
        Tok rt[2];
        changed = 0;
        memset(&O, 0, sizeof O);
#define OT(k)                                                                                                                              \
    (ri[(k) & 1] == (k) ? &rt[(k) & 1] : &T->t[k]) /* token k as it was when the pass began (a one-token macro is replaced in place) */
        /* nothing to do when the rest of the stream has neither a macro name nor a line-comment marker */
        for (i = from < 0 ? 0 : from; i < T->n; i++) {
            Tok *x = &T->t[i];
            if (x->k == K_ID && x->s && (x->s[0] == 1 || mactab_find(&mt, x->s))) {
                any = 1;
                break;
            }
        }
        if (!any)
            break;
        for (i = 0; i < T->n; i++) {
            Tok *x = &T->t[i];
            Macro *hit = 0;
            if (i >= from && x->k == K_ID && x->s) {
                Macro *cand = x->s[0] == 1 ? 0 : mactab_find(&mt, x->s);
                if (cand) {
                    int skip;
                    if (!noexp) {
                        noexp = (char *)calloc(T->n + 1, 1);
                        compute_noexpand_flags(T, ms, n, noexp);
                    }
                    skip = noexp[i];
                    if (i > 0 && OT(i - 1)->k == K_ID && OT(i - 1)->s && !strcmp(OT(i - 1)->s, "define") && OT(i - 1)->line == x->line)
                        skip = 1;
                    if (i > 0 && OT(i - 1)->s && (!strcmp(OT(i - 1)->s, ".") || !strcmp(OT(i - 1)->s, "->") || !strcmp(OT(i - 1)->s, "::")))
                        skip = 1;
                    if (!skip)
                        hit = cand;
                }
            }
            if (x->k == K_ID && x->s && x->s[0] == 1 && i >= from &&
                !(i >= 2 && OT(i - 2)->s && !strcmp(OT(i - 2)->s, "define") &&
                  OT(i - 2)->line == x->line)) { /* a marker already in the stream */
                int ln = x->line;
                if (!started) {
                    started = 1;
                    O.cap = T->n + 64;
                    O.t = (Tok *)malloc(O.cap * sizeof(Tok));
                    memcpy(O.t, T->t, i * sizeof(Tok));
                    O.n = i;
                }
                if (nextra)
                    tokens_push(&O, *x);
                while (i + 1 < T->n && T->t[i + 1].line == ln)
                    i++;
                changed = nextra ? 0 : 1;
                continue;
            }
            if (hit) {
                int ln = x->line, kill = 0, k2, keep = nextra;
                if (hit->nb == 1 && !(hit->body[0].k == K_ID && hit->body[0].s &&
                                      hit->body[0].s[0] == 1)) { /* one token: replaced in place when no copy was started */
                    Tok y = hit->body[0];
                    y.line = ln;
                    if (started)
                        tokens_push(&O, y);
                    else {
                        ri[i & 1] = i;
                        rt[i & 1] = T->t[i];
                        T->t[i] = y;
                    }
                    changed = 1;
                    continue;
                }
                if (!started) {
                    started = 1;
                    O.cap = T->n + 64;
                    O.t = (Tok *)malloc(O.cap * sizeof(Tok));
                    memcpy(O.t, T->t, i * sizeof(Tok));
                    O.n = i;
                }
                for (k2 = i - 1; k2 >= 0 && T->t[k2].line == ln; k2--)
                    if (T->t[k2].k == K_ID && T->t[k2].s && !strcmp(T->t[k2].s, "define"))
                        keep = 1; /* inside a define line the marker is kept */
                for (j = 0; j < hit->nb; j++) {
                    Tok y = hit->body[j];
                    if (y.k == K_ID && y.s && y.s[0] == 1) {
                        kill = 1;
                        y.line = ln;
                        if (keep)
                            tokens_push(&O, y);
                        break;
                    }
                    y.line = ln;
                    tokens_push(&O, y);
                }
                if (kill)
                    while (i + 1 < T->n && T->t[i + 1].line == ln)
                        i++;
                changed = 1;
            } else if (started)
                tokens_push(&O, *x);
        }
        free(noexp);
        if (!changed) {
            if (started)
                free(O.t);
            break;
        }
        if (started) {
            O.p = T->p;
            free(T->t);
            *T = O;
        }
        if (from > T->n)
            from = T->n;
    }
    if (mt.own)
        free(mt.tab);
#undef OT
}
/* ---- the top level of a program ---- */
/* The top level: define, include, import and class declarations. Consecutive define lines are collected
   and applied to the rest of the tokens in a single pass (much faster for thousands of defines). */
static void parse_program(Parser *P) {
    /* macros defined by consecutive define lines are applied to the rest of the stream in one pass (a name defined again flushes first) */
    Macro *pend = 0;
    int npend = 0, cpend = 0, q;
#define FLUSH_PEND()                                                                                                                       \
    do {                                                                                                                                   \
        if (npend) {                                                                                                                       \
            expand_macros(P->T, P->T->p, pend, npend, 0, 0);                                                                                 \
            npend = 0;                                                                                                                     \
        }                                                                                                                                  \
    } while (0)
    while (tok_cur(P)->k != K_EOF) {
        Tok *t = tok_cur(P);
        if (npend) {
            int isdef = t->k == K_ID && t->s && !strcmp(t->s, "define"), coll = 0;
            if (isdef && tok_peek(P, 1)->k == K_ID)
                for (q = 0; q < npend; q++)
                    if (pend[q].name == tok_peek(P, 1)->s)
                        coll = 1;
            if (!isdef || coll) {
                FLUSH_PEND();
                t = tok_cur(P);
            } /* the token array may have moved */
        }
        if (at_pragma(P)) {
            parse_pragma(P, NULL);
            continue;
        }
        if (t->k == K_ID && !strcmp(t->s, "class")) {
            parse_class(P);
            continue;
        }
        if (t->k == K_ID && !strcmp(t->s, "define")) {
            /* a define is a text macro: the rest of the line replaces the name wherever it is used (it may be code) */
            Macro m;
            int dl = t->line;
            Toks *T = P->T;
            m.file = g_file;
            m.line = dl;
            T->p++;
            m.name = expect_ident(P);
            m.nb = 0;
            m.body = 0;
            while (tok_cur(P)->k != K_EOF && tok_cur(P)->line == dl) {
                m.body = (Tok *)realloc(m.body, (m.nb + 1) * sizeof(Tok));
                m.body[m.nb++] = *tok_cur(P);
                T->p++;
            }
            {
                int i = mh_lookup(m.name);
                if (i >= 0) {
                    g_oldmac = g_mac[i];
                    g_hadold = 1;
                    g_mac[i] = g_mac[--g_nmac];
                    g_mhvalid = 0;
                }
            }
            {
                Toks B;
                B.t = m.body;
                B.n = m.nb;
                B.cap = m.nb;
                B.p = 0;
                expand_macros(&B, 0, g_mac, g_nmac, 0, 1);
                m.body = B.t;
                m.nb = B.n;
            }
            if (g_hadold && g_oldmac.file && !strcmp(g_oldmac.file, g_file) && g_oldmac.line == dl)
                g_hadold = 0; /* the same file included again */
            if (g_hadold) {
                int same = g_oldmac.nb == m.nb, q;
                for (q = 0; same && q < m.nb; q++) {
                    Tok *x = &g_oldmac.body[q], *y = &m.body[q];
                    if (x->k != y->k || (x->s && y->s ? strcmp(x->s, y->s) : x->s != y->s) || (x->k == K_NUM && x->n != y->n))
                        same = 0;
                }
                if (same) {
                    if (g_wextra)
                        report_warning(g_file, dl, 10004, "Constant '%s' redefined, same value", m.name);
                } else
                    report_warning(g_file, dl, 10009, "Constant '%s' redefined, different value", m.name);
                g_hadold = 0;
            }
            g_mac = (Macro *)realloc(g_mac, (g_nmac + 1) * sizeof(Macro));
            g_mac[g_nmac++] = m;
            macro_index_pushed();
            {
                int q2, hasmark = 0;
                for (q2 = 0; q2 < m.nb; q2++)
                    if (m.body[q2].k == K_ID && m.body[q2].s && m.body[q2].s[0] == 1)
                        hasmark = 1;
                if (hasmark) {
                    FLUSH_PEND();
                    expand_macros(T, T->p, &m, 1, 0, 0);
                    continue;
                }
            } /* a line-comment macro is applied alone, as soon as it is defined */
            if (tok_cur(P)->k == K_ID && tok_cur(P)->s && !strcmp(tok_cur(P)->s, "define")) { /* more defines follow: expanded together */
                if (npend == cpend) {
                    cpend = cpend ? cpend * 2 : 16;
                    pend = (Macro *)realloc(pend, cpend * sizeof(Macro));
                }
                pend[npend++] = m;
            } else {
                pend = (Macro *)realloc(pend, (npend + 1) * sizeof(Macro));
                pend[npend++] = m;
                cpend = npend;
                FLUSH_PEND();
            }
            continue;
        }
        if (t->k == K_ID && (!strcmp(t->s, "include") || !strcmp(t->s, "import"))) {
            int line = t->line;
            if (!strcmp(t->s, "import") && tok_peek(P, 1)->k == K_ID) {
                const char *mn = parse_dotted_name(P, 1);
                if (*mn) {
                    /* a binary Concept module, loaded dynamically when the program starts */
                    add_module(mn, 0);
                    P->T->p++; /* import */
                    while (tok_cur(P)->k != K_EOF && tok_cur(P)->line == line)
                        P->T->p++;
                    continue;
                }
            }
            { /* include File.con  /  include "File.con" */
                Buf nm = {0, 0, 0};
                P->T->p++;
                while (tok_cur(P)->k != K_EOF && tok_cur(P)->line == line && !at_op(P, ";")) {
                    Tok *x = tok_cur(P);
                    if (x->k == K_STR) {
                        size_t l;
                        for (l = 0; l < (size_t)x->np; l++)
                            if (!x->parts[l].isexpr)
                                buf_put(&nm, x->parts[l].text, x->parts[l].len);
                    } else if (x->k == K_NUM)
                        buf_printf(&nm, "%g", x->n);
                    else if (x->s)
                        buf_puts(&nm, x->s);
                    P->T->p++;
                }
                accept_op(P, ";");
                if (!nm.p)
                    compile_error(line, "a file name is expected after include");
                {
                    int before = g_nmac;
                    include_file(nm.p, line);
                    if (g_nmac > before)
                        expand_macros(P->T, P->T->p, g_mac, g_nmac, 0, 0);
                }
            }
            continue;
        }
        compile_error(t->line, "only class declarations are allowed at the top level");
    }
    FLUSH_PEND();
    free(pend);
#undef FLUSH_PEND
}

/* ------------------------------------------------------------ code generation */
typedef struct {
    char *e;
    int own;
} CExpr;
/* Makes a CExpr: a C expression string plus whether the caller owns a reference to it. */
static CExpr make_result(char *e, int o) {
    CExpr r;
    r.e = e;
    r.own = o;
    return r;
}

/* name tables: the id of a member (field/property) name and of a method name is its index here */
static char **g_fid;
static int g_nfid;
static char **g_mid;
static int g_nmid;
static StrMap g_fidset, g_midset;
/* Numbers names: the id of a member/method name is its index in the table, created on first use. */
static int intern_name(char ***tab, int *n, const char *s) {
    StrMap *set = tab == &g_fid ? &g_fidset : &g_midset;
    int i = strmap_get(set, s);
    if (i >= 0)
        return i;
    *tab = (char **)realloc(*tab, (*n + 1) * sizeof(char *));
    (*tab)[*n] = arena_strdup(s);
    strmap_put(set, (*tab)[*n], *n);
    return (*n)++;
}
/* Id of a member (field/property) name; becomes an index in the runtime's member tables. */
static int field_id(const char *s) {
    return intern_name(&g_fid, &g_nfid, s);
}
/* Id of a method name. */
static int method_id(const char *s) {
    return intern_name(&g_mid, &g_nmid, s);
}

typedef struct {
    char *data;
    size_t len;
} StringLit;
/* the string literal pool: g_lit[i] is emitted as L<i>; g_littab is its hash index (entries are index + 1) */
static StringLit *g_lit;
static int g_nlit;
static int *g_littab;
static unsigned g_litmask;
static unsigned literal_hash(const char *s, size_t n) {
    return string_hash(s, n);
}
/* Index of a string literal in the literal pool (equal literals are shared); emitted as L<index>. */
static int literal_index(const char *s, size_t n) {
    unsigned h;
    int i;
    if (!g_littab) {
        g_litmask = 1023;
        g_littab = (int *)calloc(g_litmask + 1, sizeof(int));
    }
    for (h = literal_hash(s, n) & g_litmask; g_littab[h]; h = (h + 1) & g_litmask) {
        i = g_littab[h] - 1;
        if (g_lit[i].len == n && !memcmp(g_lit[i].data, s, n))
            return i;
    }
    g_lit = (StringLit *)realloc(g_lit, (g_nlit + 1) * sizeof(StringLit));
    g_lit[g_nlit].data = arena_strndup(s, n);
    g_lit[g_nlit].len = n;
    g_littab[h] = g_nlit + 1;
    if ((unsigned)(g_nlit + 1) * 2 > g_litmask) {
        unsigned om = g_litmask, j;
        int *old = g_littab;
        g_litmask = (om + 1) * 2 - 1;
        g_littab = (int *)calloc(g_litmask + 1, sizeof(int));
        for (j = 0; j <= om; j++)
            if (old[j]) {
                unsigned q = literal_hash(g_lit[old[j] - 1].data, g_lit[old[j] - 1].len) & g_litmask;
                while (g_littab[q])
                    q = (q + 1) & g_litmask;
                g_littab[q] = old[j];
            }
        free(old);
    }
    return g_nlit++;
}

/* One enclosing loop or switch while a body is generated (break/continue targets). */
typedef struct {
    char *cont; /* label of the continue target, or NULL for a loop without one yet */
    int used;   /* a 'continue' jumped to the label, so the label must be emitted */
    int ntry;   /* how many try blocks were open when the loop started: break/continue must unwind the ones opened since */
    int sw;     /* 1 for a switch: break leaves it, continue skips it and goes to the loop outside */
} Loop;
/* The state of the code generator while ONE method is generated. */
typedef struct {
    Buf body;         /* the C code of the method body */
    int ind;          /* indentation level of the generated C */
    Class *cls;       /* the class of the method */
    char **loc;       /* local variables and parameters (Concept locals have function scope) */
    int nloc;
    int nt, maxt;     /* temporaries t1..tN in use now / the most used at once (they are declared at the top) */
    int nc, nlab;     /* counters for condition variables (c<N>) and labels (Lc<N>, try frames) */
    Loop loops[64];   /* the enclosing loops/switches, innermost last */
    int nloops;
    int ntry, trys[32]; /* open try blocks (their frame ids) */
    int hastry, hasawait; /* the method uses try / await (such methods are never cut in pieces) */
    char *lt;         /* lt[i]: static type of local i: 'I' (long long), 'D' (double) or 0 (any value) */
    int nofast;       /* set while generating the slow path of the in-place array store, to avoid generating the fast path again */
    Method *meth;     /* the method being generated (for var parameters) */
    size_t *cut;      /* --max-func-size: the offsets in body where the method may be cut (statement boundaries) */
    int ncut, ccut;
    size_t s0;        /* offset in body where the statements of the method body start */
} MethodGen;

/* A fresh temporary V variable t<N> of the method being generated (they are reused after every statement). */
static char *new_temp(MethodGen *g) {
    g->nt++;
    if (g->nt > g->maxt)
        g->maxt = g->nt;
    return format_alloc("t%d", g->nt);
}
/* Appends one line of C (indented) to the body of the method being generated. */
static void emit_line(MethodGen *g, const char *f, ...) {
    va_list ap;
    char *s;
    int i;
    for (i = 0; i < g->ind + 1; i++)
        buf_puts(&g->body, "    ");
    va_start(ap, f);
    s = format_alloc_v(f, ap);
    va_end(ap);
    if (g_trk_on)
        g_ntrk--;
    buf_puts(&g->body, s);
    buf_puts(&g->body, "\n");
    free(s);
}
/* Numbers made with mk(...) are not reference counted, so they need no inc/dec. */
static int is_number_literal_expr(const char *e) {
    return !strncmp(e, "mk(", 3);
}
/* Returns a C variable that holds an owned reference to r: a borrowed value is inc()ed into a new temporary. */
static char *make_owned(MethodGen *g, CExpr r) {
    char *t;
    if (r.own || is_number_literal_expr(r.e))
        return r.e;
    t = new_temp(g);
    emit_line(g, "%s = inc(%s);", t, r.e);
    return t;
}
/* make_owned as a CExpr. */
static CExpr make_owned_result(MethodGen *g, CExpr r) {
    return make_result(make_owned(g, r), 1);
}
/* dec() an owned temporary when it is no longer needed. */
static void release_result(MethodGen *g, CExpr r) {
    if (r.own && r.e)
        emit_line(g, "dec(%s);", r.e);
}
/* Is s a local variable or parameter of the method being generated? */
static int is_local(MethodGen *g, const char *s) {
    int i;
    for (i = 0; i < g->nloc; i++)
        if (!strcmp(g->loc[i], s))
            return 1;
    return 0;
}
/* The class whose code implements method m of class c (m may have been inherited). */
static const char *method_impl_class(Class *c, Method *m) {
    return m->impl ? m->impl : c->name;
}
/* names of the methods that a subclass overrides: they are called through the method table */
static char **g_virt;
static int g_nvirt;
static StrMap g_virtset;
/* Is some method called s overridden in a subclass? Such calls go through the method table, others are direct C calls. */
static int is_overridden_name(const char *s) {
    return strmap_get(&g_virtset, s) >= 0;
}
/* Does class c have a field called s? */
static int class_has_field(Class *c, const char *s) {
    int i;
    for (i = 0; i < c->nf; i++)
        if (!strcmp(c->f[i].name, s))
            return 1;
    return 0;
}
static Method *find_method(Class *c, const char *s) {
    int i;
    for (i = 0; i < c->nm; i++)
        if (!strcmp(c->m[i].name, s))
            return &c->m[i];
    return 0;
}
static int class_has_property(Class *c, const char *s) {
    int i;
    for (i = 0; i < c->npr; i++)
        if (!strcmp(c->pr[i].name, s))
            return 1;
    return 0;
}
/* "does any class have a member with this name": sets built on the first query and again after the members change */
static StrMap g_anyp, g_anyf, g_anym;
static int g_anyok, g_anync;
/* Builds the sets of every property, field and method name of any class. */
static void rebuild_member_name_sets(void) {
    int i, j;
    free(g_anyp.k);
    free(g_anyp.v);
    free(g_anyf.k);
    free(g_anyf.v);
    free(g_anym.k);
    free(g_anym.v);
    memset(&g_anyp, 0, sizeof g_anyp);
    memset(&g_anyf, 0, sizeof g_anyf);
    memset(&g_anym, 0, sizeof g_anym);
    for (i = 0; i < g_ncls; i++) {
        for (j = 0; j < g_cls[i].npr; j++)
            strmap_put(&g_anyp, g_cls[i].pr[j].name, 1);
        for (j = 0; j < g_cls[i].nf; j++)
            strmap_put(&g_anyf, g_cls[i].f[j].name, 1);
        for (j = 0; j < g_cls[i].nm; j++)
            strmap_put(&g_anym, g_cls[i].m[j].name, 1);
    }
    g_anyok = 1;
    g_anync = g_ncls;
}
/* Is there a property called s in ANY class? (used when the target class is not known at compile time) */
static int any_class_has_property(const char *s) {
    if (!g_anyok || g_anync != g_ncls)
        rebuild_member_name_sets();
    return strmap_get(&g_anyp, s) >= 0;
}
static int any_class_has_field(const char *s) {
    if (!g_anyok || g_anync != g_ncls)
        rebuild_member_name_sets();
    return strmap_get(&g_anyf, s) >= 0;
}
static int any_class_has_method(const char *s) {
    if (!g_anyok || g_anync != g_ncls)
        rebuild_member_name_sets();
    return strmap_get(&g_anym, s) >= 0;
}
/* class name -> index (g_cls moves when it grows, so the index is kept); g_clsn classes are in the map */
static StrMap g_clsset;
static int g_clsn;
static Class *find_class(const char *s) {
    int i;
    while (g_clsn < g_ncls) {
        strmap_put(&g_clsset, g_cls[g_clsn].name, g_clsn);
        g_clsn++;
    } /* classes added since the last call; a class is named when parse_class finishes the name */
    i = strmap_get(&g_clsset, s);
    return i >= 0 ? &g_cls[i] : 0;
}

/* Can evaluating n change something (assignment, call, new, ++/--, delete)? Pure expressions may be evaluated twice or reordered. */
static int has_side_effects(Node *n) {
    int i;
    if (!n)
        return 0;
    switch (n->k) {
        case N_ASG:
        case N_CALL:
        case N_NEW:
        case N_PRE:
        case N_POST:
            return 1;
        case N_UN:
            if (!strcmp(n->s, "delete") || operator_is_overloaded(n->s))
                return 1;
            break;
        case N_BIN: /* an operator of a class can do anything */
            if (operator_is_overloaded(n->s))
                return 1;
            break;
        case N_INDEX:
            if (operator_is_overloaded("[]"))
                return 1;
            break;
        default:
            break;
    }
    if (has_side_effects(n->a) || has_side_effects(n->b) || has_side_effects(NC(n)))
        return 1;
    for (i = 0; i < n->nl; i++)
        if (has_side_effects(n->list[i]))
            return 1;
    return 0;
}
/* A number as a C double literal. */
static char *c_number(double v) {
    if (v == floor(v) && fabs(v) < 1e15)
        return format_alloc("%.1f", v);
    return format_alloc("%.17g", v);
}

static Node *find_constant(const char *s);
static CExpr gen_expr(MethodGen *g, Node *n, int want);
static char *gen_condition(MethodGen *g, Node *n);
static void gen_stmt(MethodGen *g, Node *n);

/* A string with interpolation: concatenates the literal pieces and the converted expressions. */
static CExpr gen_string_expr(MethodGen *g, Node *n) {
    int i, ei = 0;
    CExpr acc = make_result(0, 0);
    int first = 1;
    for (i = 0; i < n->np; i++) {
        StrPart *p = &n->parts[i];
        if (!p->isexpr) {
            int L;
            if (!p->len && !first)
                continue;
            L = literal_index(p->text, p->len);
            if (first) {
                acc = make_result(format_alloc("LIT(%d)", L), 0);
                first = 0;
            } else {
                char *t = new_temp(g);
                emit_line(g, "%s = op_add(%s, LIT(%d));", t, acc.e, L);
                release_result(g, acc);
                acc = make_result(t, 1);
            }
        } else {
            CExpr v;
            if (first) {
                acc = make_result(format_alloc("LIT(%d)", literal_index("", 0)), 0);
                first = 0;
            }
            v = gen_expr(g, n->list[ei++], 1);
            {
                char *t = new_temp(g);
                emit_line(g, "%s = op_add(%s, %s);", t, acc.e, v.e);
                release_result(g, acc);
                release_result(g, v);
                acc = make_result(t, 1);
            }
        }
    }
    if (first)
        acc = make_result(format_alloc("LIT(%d)", literal_index("", 0)), 0);
    return acc;
}

/* lvalues: a variable, a member or an array element */
enum { LV_LOC, LV_MEM, LV_IDX };
typedef struct LValue_s {
    int kind;
    char *local;
    char *obj;
    int objown;
    char *idx;
    int idxown;
    int fid;
    int dyn;
    int mid;
    int plain;           /* stored by a plain assignment (only that one changes a character of a string) */
    Node *base;          /* element: the expression of the container, when it can be assigned to */
    struct LValue_s *bl; /* element: the container as an lvalue, evaluated once (its expression has side effects) */
} LValue;
/* Is a a local variable or 'this'? Those are plain C variables that need no temporary. */
static int is_local_or_this(MethodGen *g, Node *a) {
    return (a->k == N_ID && (is_local(g, a->s) || !strcmp(a->s, "this")));
}
/* Describes an assignable place (local, member of an object, array element): evaluates the object and index once
   so that compound assignments (a.b += 1) and ++ do not evaluate them twice. See lvalue_load/store/release. */
static int is_lvalue(MethodGen *g, Node *x);
static CExpr lvalue_load(MethodGen *g, LValue *l);
static LValue gen_lvalue(MethodGen *g, Node *n) {
    LValue l;
    memset(&l, 0, sizeof l);
    if (n->k == N_COND) /* (c ? a : b)++ : the change would be lost */
        compile_error(n->line, "the result of ?: cannot be changed");
    if (n->k == N_ID) {
        if (is_local(g, n->s)) {
            l.kind = LV_LOC;
            l.local = format_alloc("l_%s", n->s);
            return l;
        }
        if (g->cls && (class_has_field(g->cls, n->s) || class_has_property(g->cls, n->s))) {
            l.kind = LV_MEM;
            l.obj = "self";
            l.fid = field_id(n->s);
            l.dyn = any_class_has_property(n->s) || any_class_has_method(n->s);
            l.mid = any_class_has_method(n->s) ? method_id(n->s) : -1;
            return l;
        }
        compile_error(n->line, "undefined variable '%s'", n->s);
    }
    if (n->k == N_MEMBER) {
        CExpr o = gen_expr(g, n->a, 1);
        if (!o.own && !is_local_or_this(g, n->a))
            o = make_owned_result(g, o);
        l.kind = LV_MEM;
        l.obj = o.e;
        l.objown = o.own;
        l.fid = field_id(n->s);
        l.dyn = any_class_has_property(n->s) || any_class_has_method(n->s);
        l.mid = any_class_has_method(n->s) ? method_id(n->s) : -1;
        return l;
    }
    if (n->k != N_INDEX) /* ++length x, 5++, f()++ and so on */
        compile_error(n->line, "invalid assignment target");
    {
        CExpr o, i;
        if (is_lvalue(g, n->a))
            l.base = n->a;
        if (l.base && has_side_effects(l.base)) { /* s[k] = v on a string stores a new string in the container */
            l.bl = xmalloc(sizeof(LValue));
            *l.bl = gen_lvalue(g, l.base);
            o = lvalue_load(g, l.bl);
        } else
            o = gen_expr(g, n->a, 1);
        if (!o.own && !is_local_or_this(g, n->a))
            o = make_owned_result(g, o);
        i = gen_expr(g, n->b, 1);
        if (!i.own)
            i = make_owned_result(g, i);
        l.kind = LV_IDX;
        l.obj = o.e;
        l.objown = o.own;
        l.idx = i.e;
        l.idxown = 1;
        return l;
    }
}
/* Reads the current value of an lvalue. */
static CExpr lvalue_load(MethodGen *g, LValue *l) {
    char *t;
    if (l->kind == LV_LOC)
        return make_result(l->local, 0);
    t = new_temp(g);
    if (l->kind == LV_MEM && l->dyn) {
        emit_line(g, "%s = mgetd(%s, %d, %d);", t, l->obj, l->fid, l->mid);
        return make_result(t, 1);
    }
    if (l->kind == LV_MEM) {
        emit_line(g, "%s = mget(%s, %d);", t, l->obj, l->fid);
        return make_result(t, 0);
    }
    emit_line(g, "%s = op_index(%s, %s);", t, l->obj, l->idx);
    return make_result(t, 1);
}
/* Stores v in an lvalue (the old value is released). */
static void lvalue_release(MethodGen *g, LValue *l);
static void lvalue_store(MethodGen *g, LValue *l, const char *v) {
    if (l->kind == LV_LOC)
        emit_line(g, "{ V o_ = %s; %s = %s; dec(o_); }", l->local, l->local, v);
    else if (l->kind == LV_MEM)
        emit_line(g, "%s(%s, %d, %s);", l->dyn ? "msetp" : "mset", l->obj, l->fid, v);
    else if (!l->plain) /* s[k] += v and the like leave a string as it is, as in the interpreter */
        emit_line(g, "if (%s.t == T_S) dec(%s); else arr_set(%s, %s, %s);", l->obj, v, l->obj, l->idx, v);
    else {
        static int uid;
        int id = ++uid;
        char *ns = format_alloc("ns%d_", id);
        emit_line(g, "if (%s.t == T_S) {", l->obj);
        g->ind++;
        emit_line(g, "V sv%d_ = %s, %s;", id, v, ns);
        if (l->base) {
            emit_line(g, "if (str_setidx(%s, %s, sv%d_, &%s)) {", l->obj, l->idx, id, ns);
            g->ind++;
            if (l->bl) {
                l->bl->plain = 0; /* s[i][0] = v on a string changes nothing */
                lvalue_store(g, l->bl, ns);
            } else {
                LValue b = gen_lvalue(g, l->base);
                b.plain = 0;
                lvalue_store(g, &b, ns);
                lvalue_release(g, &b);
            }
            g->ind--;
            emit_line(g, "}");
        } else /* a temporary string: the change is lost */
            emit_line(g, "if (str_setidx(%s, %s, sv%d_, &%s)) dec(%s);", l->obj, l->idx, id, ns, ns);
        emit_line(g, "dec(sv%d_);", id);
        g->ind--;
        emit_line(g, "} else");
        emit_line(g, "    arr_set(%s, %s, %s);", l->obj, l->idx, v);
    }
}
/* Releases the temporaries that gen_lvalue evaluated for the object and the index. */
static void lvalue_release(MethodGen *g, LValue *l) {
    if (l->objown)
        emit_line(g, "dec(%s);", l->obj);
    if (l->idxown)
        emit_line(g, "dec(%s);", l->idx);
    if (l->bl)
        lvalue_release(g, l->bl);
}

/* evaluates the arguments (each one owned) and emits "t = <prefix>n, ar);" */
/* the argument positions (bit mask) that a method called NAME takes by reference */
static unsigned var_param_mask(const char *name) {
    unsigned m = 0;
    int i, j, k;
    for (i = 0; i < g_ncls; i++)
        for (j = 0; j < g_cls[i].nm; j++)
            if (!strcmp(g_cls[i].m[j].name, name))
                for (k = 0; k < g_cls[i].m[j].np && k < 31; k++)
                    if (g_cls[i].m[j].params[k].ref)
                        m |= 1u << k;
    return m;
}
/* Does some class define the operator sym with a parameter taken by reference: operator=(var x)? */
static int operator_takes_var(const char *sym) {
    static char known[sizeof OVD / sizeof OVD[0]]; /* 0 not looked up yet, 1 no, 2 yes */
    int i = overload_by_symbol(sym);
    if (i < 0 || !g_ovhas[i] || !strcmp(sym, "||")) /* the interpreter passes a copy to operator|| */
        return 0;
    if (!known[i])
        known[i] = (var_param_mask(format_alloc("__op_%s", OVD[i].mn)) & 1) ? 2 : 1;
    return known[i] == 2;
}
/* Can x be passed to a 'var' parameter (a variable, a member or an element)? */
static int is_lvalue(MethodGen *g, Node *x) {
    return (x->k == N_ID && (is_local(g, x->s) || (g->cls && class_has_field(g->cls, x->s)))) || x->k == N_MEMBER || x->k == N_INDEX;
}
/* a call through a delegate: the callee is unknown, so every argument that is a variable may be a var parameter that gets a new value */
static unsigned delegate_var_mask(MethodGen *g, Node **a, int n) {
    unsigned m = 0;
    int i;
    for (i = 0; i < n && i < 31; i++)
        if (is_lvalue(g, a[i]) || (a[i]->k == N_ASG && is_lvalue(g, a[i]->a)))
            m |= 1u << i;
    return m;
}
static int local_num_type(MethodGen *g, const char *s);
/* The right operand of an operator that some class defines with a 'var' parameter: when the operand is a variable, a member or an
   element, the value that the operator gives to its parameter is stored back there. Use: ref_operand() evaluates the operand,
   the operator is called between ref_begin() and ref_end(). For any other operand these do nothing special. */
typedef struct {
    int on, id;
    LValue l;
} RefOperand;
static CExpr ref_operand(MethodGen *g, RefOperand *r, const char *sym, Node *b) {
    static int uid;
    r->on = operator_takes_var(sym) && is_lvalue(g, b) && !(b->k == N_ID && local_num_type(g, b->s));
    if (!r->on)
        return gen_expr(g, b, 1);
    r->id = ++uid;
    r->l = gen_lvalue(g, b);
    return lvalue_load(g, &r->l);
}
static void ref_begin(MethodGen *g, RefOperand *r) {
    if (!r->on)
        return;
    emit_line(g, "{ V rv%d_; rv%d_.t = -1; g_ovw = &rv%d_;", r->id, r->id, r->id);
    g->ind++;
}
static void ref_end(MethodGen *g, RefOperand *r) {
    if (!r->on)
        return;
    emit_line(g, "g_ovw = NULL;");
    emit_line(g, "if (rv%d_.t >= 0) {", r->id);
    g->ind++;
    lvalue_store(g, &r->l, format_alloc("rv%d_", r->id));
    g->ind--;
    emit_line(g, "}");
    g->ind--;
    emit_line(g, "}");
}
static void ref_release(MethodGen *g, RefOperand *r) {
    if (r->on)
        lvalue_release(g, &r->l);
}
/* The condition of the fast s += b (see str_app in the runtime), or NULL when there is no such way for this target. */
static char *string_append_test(LValue *l, CExpr cu, CExpr b, char **place) {
    if (l->kind == LV_LOC)
        *place = format_alloc("&%s", l->local);
    else if (l->kind == LV_MEM && !l->dyn)
        *place = format_alloc("mem_ptr(%s, %d)", l->obj, l->fid);
    else if (l->kind == LV_IDX)
        *place = format_alloc("elm_ptr(%s, %s, %s)", l->obj, l->idx, b.e);
    else
        return 0;
    return format_alloc("str_app(%s, %s, %s)", *place, cu.own ? format_alloc("&%s", cu.e) : "NULL", b.e);
}
/* an argument such as (var buffer = "") is the variable itself, assigned before the call: the callee may write to it */
static Node *hoist_asg(MethodGen *g, Node *x);
/* the array has one extra slot: a callee that changes a var parameter stores the new value in its slot and sets the bit in ar[n].t */
static CExpr emit_invoke_m(MethodGen *g, const char *prefix, Node **args, int nargs, unsigned mask) {
    int i;
    char *t;
    Buf b = {0, 0, 0};
    LValue lvs[32];
    int islv[32];
    if (nargs > 31)
        compile_error(args[0]->line, "too many arguments in a call");
    for (i = 0; i < nargs; i++) {
        char *o;
        if (mask & (1u << i))
            args[i] = hoist_asg(g, args[i]);
        islv[i] = (mask & (1u << i)) && is_lvalue(g, args[i]);
        if (islv[i]) {
            CExpr cur;
            lvs[i] = gen_lvalue(g, args[i]);
            cur = lvalue_load(g, &lvs[i]);
            o = make_owned(g, cur);
        } else {
            CExpr r = gen_expr(g, args[i], 1);
            o = make_owned(g, r);
        }
        if (i)
            buf_puts(&b, ", ");
        buf_puts(&b, o);
    }
    t = new_temp(g);
    if (nargs) {
        emit_line(g, "{ V ar[%d] = { %s, { 0 } }; %s = %s%d, ar);", nargs + 1, b.p, t, prefix, nargs);
        for (i = 0; i < nargs; i++) {
            if (!(mask & (1u << i)))
                continue;
            emit_line(g, "if (ar[%d].t & %d) {", nargs, 1 << i);
            g->ind++;
            if (islv[i])
                lvalue_store(g, &lvs[i], format_alloc("ar[%d]", i));
            else
                emit_line(g, "dec(ar[%d]);", i);
            g->ind--;
            emit_line(g, "}");
        }
        for (i = 0; i < nargs; i++)
            if (islv[i])
                lvalue_release(g, &lvs[i]);
        emit_line(g, "}");
    } else
        emit_line(g, "%s = %s0, NULL);", t, prefix);
    return make_result(t, 1);
}
/* emit_invoke_m with no var parameters. */
static CExpr emit_invoke(MethodGen *g, const char *prefix, Node **args, int nargs) {
    return emit_invoke_m(g, prefix, args, nargs, 0);
}
/* Does any of the n expressions have side effects? */
static int any_has_side_effects(Node **a, int n) {
    int i;
    for (i = 0; i < n; i++)
        if (has_side_effects(a[i]))
            return 1;
    return 0;
}

/* C macro of the runtime for a comparison operator (LT LE GT GE EQ NE), or NULL. */
static const char *relational_macro(const char *op) {
    if (!strcmp(op, "<"))
        return "LT";
    if (!strcmp(op, "<="))
        return "LE";
    if (!strcmp(op, ">"))
        return "GT";
    if (!strcmp(op, ">="))
        return "GE";
    if (!strcmp(op, "=="))
        return "EQ";
    if (!strcmp(op, "!="))
        return "NE";
    return 0;
}
/* Runtime function for / % << >> & ^ | (+ - * have their own macros), or NULL. */
static const char *arith_runtime_fn(const char *op) {
    if (!strcmp(op, "/"))
        return "op_div";
    if (!strcmp(op, "%"))
        return "op_rem";
    if (!strcmp(op, "<<"))
        return "op_shl";
    if (!strcmp(op, ">>"))
        return "op_shr";
    if (!strcmp(op, "&"))
        return "op_and";
    if (!strcmp(op, "^"))
        return "op_xor";
    if (!strcmp(op, "|"))
        return "op_or";
    return 0;
}
/* t = a OP b for + - * and the function based operators; a and b are simple expressions */
static void emit_arith(MethodGen *g, const char *t, const char *op, const char *a, const char *b, int line) {
    if (!strcmp(op, "+"))
        emit_line(g, "ADD(%s, %s, %s);", t, a, b);
    else if (!strcmp(op, "-"))
        emit_line(g, "SUB(%s, %s, %s);", t, a, b);
    else if (!strcmp(op, "*"))
        emit_line(g, "MUL(%s, %s, %s);", t, a, b);
    else if (arith_runtime_fn(op))
        emit_line(g, "%s = %s(%s, %s);", t, arith_runtime_fn(op), a, b);
    else
        compile_error(line, "unsupported operator '%s'", op);
}

/* functions built into the interpreter (implemented in the runtime as bf_<name>) */
static const char *BF_NAMES[] = {
    "abs",          "acos",       "acosh",    "asin",      "asinh",   "atan",    "atanh",        "atan2",     "cbrt",      "ceil",
    "cos",          "cosh",       "exp",      "expm1",     "floor",   "hypot",   "log",          "log1p",     "log10",     "log2",
    "pow",          "round",      "sin",      "sinh",      "sqrt",    "tan",     "tanh",         "trunc",     "rand",      "srand",
    "milliseconds", "time",       "timezone", "localtime", "gmtime",  "__epoch", "formatdate",   "callstack", "log_log",   "log_level",
    "log_quiet",    "log_colors", "log_file", "RE_create", "RE_exec", "RE_test", "RE_lastindex", "RE_done",   "__resolve", 0};
/* ---- built-in functions and native module calls ---- */
/* Is s a function that the interpreter builds in (implemented as bf_<name> in the runtime)? */
static int is_builtin_function(const char *s) {
    int i;
    for (i = 0; BF_NAMES[i]; i++)
        if (!strcmp(BF_NAMES[i], s)) {
            if (!strcmp(s, "__resolve"))
                g_async = 1;
            return 1;
        }
    return 0;
}
/* the functions of the built-in class Math */
static int is_math_function(const char *s) {
    static const char *m[] = {"abs", "acos",  "acosh", "asin",  "asinh", "atan",  "atanh", "atan2", "cbrt",  "ceil",
                              "cos", "cosh",  "exp",   "expm1", "floor", "hypot", "log",   "log1p", "log10", "log2",
                              "pow", "round", "sin",   "sqrt",  "tan",   "tanh",  "trunc", "rand",  "srand", 0};
    int i;
    for (i = 0; m[i]; i++)
        if (!strcmp(m[i], s))
            return 1;
    return 0;
}
static void check_call_args(Class *c, Method *m, Node **args, int na, int line);
static int isancestor(Class *a, Class *d) { /* a is d or one of its ancestors */
    int i;
    if (a == d)
        return 1;
    for (i = 0; i < d->npar; i++) {
        Class *p = find_class(d->par[i]);
        if (p && isancestor(a, p))
            return 1;
    }
    return 0;
}
static int g_nsite;
/* call of a function exported by a binary module: arguments that are variables are written back
   when the module assigns to them (output parameters) */
static CExpr emit_native_call(MethodGen *g, Node *n) {
    int i, id = g_nsite++, N = n->nl;
    LValue lvs[32];
    int islv[32];
    char *t;
    if (N > 32)
        compile_error(n->line, "too many arguments in the call to '%s'", n->a->s);
    g_native_used = 1;
    emit_line(g, "{ V a%d[%d]; unsigned dm%d = 0; static void *site%d;", id, N ? N : 1, id, id);
    for (i = 0; i < N; i++) {
        Node *x = n->list[i] = hoist_asg(g, n->list[i]);
        islv[i] = (x->k == N_ID && (is_local(g, x->s) || (g->cls && class_has_field(g->cls, x->s)))) || x->k == N_MEMBER || x->k == N_INDEX;
        if (islv[i]) {
            CExpr cur;
            lvs[i] = gen_lvalue(g, x);
            cur = lvalue_load(g, &lvs[i]);
            emit_line(g, "a%d[%d] = %s;", id, i, make_owned(g, cur));
        } else {
            CExpr r = gen_expr(g, x, 1);
            emit_line(g, "a%d[%d] = %s;", id, i, make_owned(g, r));
        }
    }
    t = new_temp(g);
    emit_line(g, "%s = rt_ncall(\"%s\", &site%d, %d, a%d, &dm%d);", t, n->a->s, id, N, id, id);
    for (i = 0; i < N; i++) {
        if (!islv[i])
            continue;
        emit_line(g, "if (dm%d & %uu) {", id, 1u << i);
        g->ind++;
        lvalue_store(g, &lvs[i], format_alloc("inc(a%d[%d])", id, i));
        g->ind--;
        emit_line(g, "}");
    }
    for (i = 0; i < N; i++)
        emit_line(g, "dec(a%d[%d]);", id, i);
    for (i = 0; i < N; i++)
        if (islv[i])
            lvalue_release(g, &lvs[i]);
    emit_line(g, "}");
    return make_result(t, 1);
}

/* ---- typed locals: a local that provably only ever holds numbers is a C long long / double instead of a tagged value ---- */
static int local_num_type(MethodGen *g, const char *s) {
    int i;
    if (!g->lt)
        return 0;
    for (i = 0; i < g->nloc; i++)
        if (!strcmp(g->loc[i], s))
            return g->lt[i];
    return 0;
}
/* Static type of an expression made of numbers and typed locals: 'I' (integer, long long), 'D' (double) or 0 (unknown). */
static int expr_num_type(MethodGen *g, Node *n) {
    int ta, tb;
    const char *op;
    if (!n)
        return 0;
    switch (n->k) {
        case N_NUM:
            return (n->n == floor(n->n) && fabs(n->n) < 9e15) ? 'I' : 'D';
        case N_ID:
            if (is_local(g, n->s))
                return local_num_type(g, n->s);
            if (!strcmp(n->s, "true") || !strcmp(n->s, "false") || !strcmp(n->s, "null"))
                return 'I';
            return 0;
        case N_UN:
            op = n->s;
            ta = expr_num_type(g, n->a);
            if (!ta)
                return 0;
            if (!strcmp(op, "-") || !strcmp(op, "+"))
                return ta;
            if (!strcmp(op, "~") || !strcmp(op, "!"))
                return 'I';
            return 0;
        case N_BIN:
            op = n->s;
            ta = expr_num_type(g, n->a);
            tb = expr_num_type(g, n->b);
            if (!ta || !tb)
                return 0;
            if (!strcmp(op, "+") || !strcmp(op, "-"))
                return (ta == 'I' && tb == 'I') ? 'I' : 'D';
            if (!strcmp(op, "*") || !strcmp(op, "/")) /* a product can outgrow a 64-bit integer: computed as a double, like Concept */
                return 'D';
            if (!strcmp(op, "%") || !strcmp(op, "&") || !strcmp(op, "|") || !strcmp(op, "^") || !strcmp(op, "<<") || !strcmp(op, ">>") ||
                !strcmp(op, "<") || !strcmp(op, "<=") || !strcmp(op, ">") || !strcmp(op, ">=") || !strcmp(op, "==") || !strcmp(op, "!=") ||
                !strcmp(op, "&&") || !strcmp(op, "||"))
                return 'I';
            return 0;
        case N_COND:
            ta = expr_num_type(g, n->b);
            tb = expr_num_type(g, NC(n));
            if (!ta || !tb)
                return 0;
            return (ta == 'I' && tb == 'I') ? 'I' : 'D';
        case N_ASG:
            if (n->a->k == N_ID && is_local(g, n->a->s) && strcmp(n->s, "=&") && expr_num_type(g, n->b))
                return local_num_type(g, n->a->s);
            return 0;
        case N_PRE:
        case N_POST:
            if (n->a->k == N_ID && is_local(g, n->a->s))
                return local_num_type(g, n->a->s);
            return 0;
        default:
            return 0;
    }
}
/* a pure expression made only of numbers and typed locals: it can be one C expression */
static int is_native_numeric_expr(MethodGen *g, Node *n) {
    if (!n || !expr_num_type(g, n))
        return 0;
    switch (n->k) {
        case N_NUM:
        case N_ID:
            return 1;
        case N_UN:
            return is_native_numeric_expr(g, n->a);
        case N_BIN:
            return is_native_numeric_expr(g, n->a) && is_native_numeric_expr(g, n->b);
        case N_COND:
            return is_native_numeric_expr(g, n->a) && is_native_numeric_expr(g, n->b) && is_native_numeric_expr(g, NC(n));
        default:
            return 0;
    }
}
/* Does n contain / or %? Division by zero is a runtime error, so such statements must record their line number. */
static int has_division(Node *n) {
    int i;
    if (!n)
        return 0;
    if (n->k == N_BIN && (!strcmp(n->s, "/") || !strcmp(n->s, "%")))
        return 1;
    if (n->k == N_ASG && n->s && (!strcmp(n->s, "/=") || !strcmp(n->s, "%=")))
        return 1;
    if (has_division(n->a) || has_division(n->b) || has_division(NC(n)))
        return 1;
    for (i = 0; i < n->nl; i++)
        if (has_division(n->list[i]))
            return 1;
    return 0;
}
/* the statement cannot fail, so its line number need not be recorded */
static int stmt_cannot_fail(MethodGen *g, Node *n) {
    if (!n || has_division(n))
        return 0;
    if (is_native_numeric_expr(g, n))
        return 1;
    if (n->k == N_ASG && n->a->k == N_ID && local_num_type(g, n->a->s) && strcmp(n->s, "=&"))
        return is_native_numeric_expr(g, n->b);
    if ((n->k == N_PRE || n->k == N_POST) && n->a->k == N_ID && local_num_type(g, n->a->s))
        return 1;
    return 0;
}
/* Generates a pure numeric expression as ONE C expression over long long / double variables (no tagged values). */
static char *gen_numeric_expr(MethodGen *g, Node *n) {
    char *a, *b;
    const char *op;
    int ta, tb;
    switch (n->k) {
        case N_NUM:
            return expr_num_type(g, n) == 'I' ? format_alloc("%lldLL", (long long)n->n) : format_alloc("%s", c_number(n->n));
        case N_ID:
            if (is_local(g, n->s))
                return format_alloc("n_%s", n->s);
            return format_alloc("%dLL", !strcmp(n->s, "true") ? 1 : 0);
        case N_UN:
            op = n->s;
            a = gen_numeric_expr(g, n->a);
            if (!strcmp(op, "-"))
                return format_alloc("(-(%s))", a);
            if (!strcmp(op, "+"))
                return a;
            if (!strcmp(op, "~")) /* unsigned 32-bit, as the interpreter */
                return format_alloc("((long long)~%s)", expr_num_type(g, n->a) == 'I' ? format_alloc("(unsigned int)(%s)", a) : format_alloc("u32(%s)", a));
            return format_alloc("((long long)!(%s))", a);
        case N_COND: /* C evaluates only the chosen side */
            a = gen_numeric_expr(g, n->a);
            b = gen_numeric_expr(g, n->b);
            return format_alloc("((%s) != 0 ? (%s) : (%s))", a, b, gen_numeric_expr(g, NC(n)));
        default:
            break;
    }
    op = n->s;
    ta = expr_num_type(g, n->a);
    tb = expr_num_type(g, n->b);
    a = gen_numeric_expr(g, n->a);
    b = gen_numeric_expr(g, n->b);
    if (!strcmp(op, "+") || !strcmp(op, "-") || !strcmp(op, "*")) {
        if (ta == 'I' && tb == 'I' && op[0] != '*')
            return format_alloc("(%s %s %s)", a, op, b);
        return format_alloc("((double)(%s) %s (double)(%s))", a, op, b);
    }
    if (!strcmp(op, "/"))
        return format_alloc("d_div((double)(%s), (double)(%s))", a, b);
    if (!strcmp(op, "%"))
        return format_alloc("i_rem((long long)(%s), (long long)(%s))", a, b);
    if (!strcmp(op, "&") || !strcmp(op, "|") || !strcmp(op, "^") || !strcmp(op, "<<") || !strcmp(op, ">>")) {
        /* unsigned 32-bit operands, shift counts modulo 32 (as the interpreter) */
        char *ua = ta == 'I' ? format_alloc("(unsigned int)(%s)", a) : format_alloc("u32(%s)", a);
        char *ub = tb == 'I' ? format_alloc("(unsigned int)(%s)", b) : format_alloc("u32(%s)", b);
        if (op[0] == '<' || op[0] == '>')
            return format_alloc("((long long)(%s %s (%s & 31)))", ua, op, ub);
        return format_alloc("((long long)(%s %s %s))", ua, op, ub);
    }
    if (!strcmp(op, "&&"))
        return format_alloc("((long long)((%s) != 0 && (%s) != 0))", a, b);
    if (!strcmp(op, "||"))
        return format_alloc("((long long)((%s) != 0 || (%s) != 0))", a, b);
    if (ta == 'I' && tb == 'I')
        return format_alloc("((long long)(%s %s %s))", a, op, b);
    return format_alloc("((long long)((double)(%s) %s (double)(%s)))", a, op, b);
}

/* inference: which locals can be typed */
typedef struct {
    int x;
    Node *rhs;
    const char *bop;
} TDef;
typedef struct {
    TDef *d;
    int n;
} TDefs;
/* Index of the local s, or -1. */
static int local_index(MethodGen *g, const char *s) {
    int i;
    for (i = 0; i < g->nloc; i++)
        if (!strcmp(g->loc[i], s))
            return i;
    return -1;
}
/* Type inference: a local passed as a 'var' argument may change in the callee, so it can not be typed. */
static void ti_disqualify_target(MethodGen *g, Node *n) {
    if (n && n->k == N_ASG)
        n = n->a; /* f(var x = 1) */
    if (n && n->k == N_ID) {
        int i = local_index(g, n->s);
        if (i >= 0)
            g->lt[i] = 0;
    }
}
/* Type inference: records 'local x gets the value of rhs'. */
static void ti_add_def(TDefs *D, int x, Node *rhs, const char *bop) {
    D->d = (TDef *)realloc(D->d, (D->n + 1) * sizeof(TDef));
    D->d[D->n].x = x;
    D->d[D->n].rhs = rhs;
    D->d[D->n].bop = bop;
    D->n++;
}
/* 'x = c ? a : b' is two definitions of x, as with if / else */
static void ti_add_value(TDefs *D, int x, Node *rhs, const char *bop) {
    if (rhs && rhs->k == N_COND) {
        ti_add_value(D, x, rhs->b, bop);
        ti_add_value(D, x, NC(rhs), bop);
    } else
        ti_add_def(D, x, rhs, bop);
}
/* =& also touches its source: each side of a ?: */
static void ti_disqualify_source(MethodGen *g, Node *n) {
    if (n && n->k == N_COND) {
        ti_disqualify_source(g, n->b);
        ti_disqualify_source(g, NC(n));
    } else
        ti_disqualify_target(g, n);
}
/* Type inference: walks a statement tree collecting every assignment to a local; anything that is not
   a plain number operation removes the local from the candidates. */
static void ti_collect_defs(MethodGen *g, Node *n, TDefs *D) {
    int i;
    if (!n)
        return;
    switch (n->k) {
        case N_CALL:
            ti_disqualify_target(g, n->a);
            if (n->a && n->a->k == N_MEMBER)
                ti_disqualify_target(g, n->a->a);
            for (i = 0; i < n->nl; i++)
                ti_disqualify_target(g, n->list[i]);
            break;
        case N_NEW:
            for (i = 0; i < n->nl; i++)
                ti_disqualify_target(g, n->list[i]);
            break;
        case N_MEMBER:
        case N_INDEX:
            ti_disqualify_target(g, n->a);
            break;
        case N_BIN:
            if (operator_takes_var(n->s))
                ti_disqualify_target(g, n->b);
            break;
        case N_UN:
            if (n->s && !strcmp(n->s, "delete")) {
                ti_disqualify_target(g, n->a);
                if (n->a && (n->a->k == N_INDEX || n->a->k == N_MEMBER))
                    ti_disqualify_target(g, n->a->a);
            }
            break;
        case N_ASG:
            if (n->s && operator_takes_var(n->s))
                ti_disqualify_target(g, n->b);
            if (n->s && !strcmp(n->s, "=&")) {
                ti_disqualify_target(g, n->a);
                ti_disqualify_source(g, n->b);
            } else if (n->a->k == N_ID && local_index(g, n->a->s) >= 0) {
                const char *bop = 0;
                char *op = 0;
                int bad = 0;
                if (strcmp(n->s, "=")) {
                    size_t k = strlen(n->s) - 1;
                    op = (char *)xmalloc(k + 1);
                    memcpy(op, n->s, k);
                    op[k] = 0;
                    bop = op;
                    if (strcmp(op, "+") && strcmp(op, "-") && strcmp(op, "*") && strcmp(op, "/") && strcmp(op, "%") && strcmp(op, "&") &&
                        strcmp(op, "|") && strcmp(op, "^") && strcmp(op, "<<") && strcmp(op, ">>"))
                        bad = 1;
                }
                if (bad)
                    ti_disqualify_target(g, n->a);
                else
                    ti_add_value(D, local_index(g, n->a->s), n->b, bop);
            }
            break;
        case N_PRE:
        case N_POST:
            if (n->a->k == N_ID && local_index(g, n->a->s) >= 0)
                ti_add_def(D, local_index(g, n->a->s), 0, "+");
            break;
        case S_VAR:
            for (i = 0; i < n->nl; i++)
                if (n->list[i]->a)
                    ti_add_value(D, local_index(g, n->list[i]->s), n->list[i]->a, 0);
            break;
        case S_TRY: {
            int j = local_index(g, n->s);
            if (j >= 0)
                g->lt[j] = 0;
        } break;
        default:
            break;
    }
    ti_collect_defs(g, n->a, D);
    ti_collect_defs(g, n->b, D);
    ti_collect_defs(g, NC(n), D);
    ti_collect_defs(g, ND(n), D);
    for (i = 0; i < n->nl; i++)
        ti_collect_defs(g, n->list[i], D);
}
/* Type inference: counts how many times each local is mentioned. */
static void ti_count_refs(MethodGen *g, Node *n, int *cnt) {
    int i;
    if (!n)
        return;
    if (n->k == N_ID) {
        int j = local_index(g, n->s);
        if (j >= 0)
            cnt[j]++;
    }
    ti_count_refs(g, n->a, cnt);
    ti_count_refs(g, n->b, cnt);
    ti_count_refs(g, NC(n), cnt);
    for (i = 0; i < n->nl; i++)
        ti_count_refs(g, n->list[i], cnt);
}
/* Does n contain * or <<? An integer product or shift may overflow, so those operands are computed as doubles. */
static int ti_has_mul_shift(Node *n) {
    int i;
    if (!n)
        return 0;
    if (n->k == N_BIN && (!strcmp(n->s, "*") || !strcmp(n->s, "<<")))
        return 1;
    if (ti_has_mul_shift(n->a) || ti_has_mul_shift(n->b) || ti_has_mul_shift(NC(n)))
        return 1;
    for (i = 0; i < n->nl; i++)
        if (ti_has_mul_shift(n->list[i]))
            return 1;
    return 0;
}
/* Type of an arithmetic result: integer only when both sides are integers (and the operator keeps integers). */
static int ti_op_type(const char *op, int tx, int tr) {
    if (!strcmp(op, "+") || !strcmp(op, "-"))
        return (tx == 'I' && tr == 'I') ? 'I' : 'D';
    if (!strcmp(op, "*") || !strcmp(op, "/"))
        return 'D';
    return 'I';
}
/* Finds the locals that provably only ever hold numbers (initial value and every assignment are numeric)
   and records 'I' or 'D' in g->lt. Those become C long long / double variables instead of tagged values.
   Iterates until nothing changes, because the type of one local depends on the others. */
static void infer_types(MethodGen *g, Node *a, Node *b) {
    TDefs D = {0, 0};
    int i, j, k, changed, N = g->nloc;
    char *reach;
    g->lt = (char *)calloc(N + 1, 1);
    if (g->hastry || N == 0 || getenv("CONCEPTC_NOTYPES"))
        return;
    for (i = 0; i < N; i++)
        g->lt[i] = 'I';
    for (i = 0; g->meth && i < g->meth->np; i++) {
        int x = local_index(g, g->meth->params[i].name);
        if (x >= 0)
            g->lt[x] = 0;
    }
    ti_collect_defs(g, a, &D);
    ti_collect_defs(g, b, &D);
    reach = (char *)calloc((size_t)N * N + 1, 1);
    do {
        do { /* widen: I -> D -> any, until stable */
            changed = 0;
            for (i = 0; i < D.n; i++) {
                TDef *d = &D.d[i];
                int tr, nt;
                if (!g->lt[d->x])
                    continue;
                tr = d->rhs ? expr_num_type(g, d->rhs) : 'I';
                if (!d->bop)
                    nt = tr;
                else if (!tr)
                    nt = 0;
                else
                    nt = ti_op_type(d->bop, g->lt[d->x], tr);
                if (!nt) {
                    g->lt[d->x] = 0;
                    changed = 1;
                } else if (nt == 'D' && g->lt[d->x] == 'I') {
                    g->lt[d->x] = 'D';
                    changed = 1;
                }
            }
        } while (changed);
        /* growth guard: an integer that feeds itself through a multiplication or several terms could overflow where a double would not */
        memset(reach, 0, (size_t)N * N);
        for (i = 0; i < D.n; i++) {
            int *cnt = (int *)calloc(N, sizeof(int));
            TDef *d = &D.d[i];
            if (g->lt[d->x] == 'I') {
                ti_count_refs(g, d->rhs, cnt);
                if (d->bop)
                    cnt[d->x]++;
                for (j = 0; j < N; j++)
                    if (cnt[j] && g->lt[j] == 'I')
                        reach[d->x * N + j] = 1;
            }
            free(cnt);
        }
        for (k = 0; k < N; k++)
            for (i = 0; i < N; i++)
                if (reach[i * N + k])
                    for (j = 0; j < N; j++)
                        if (reach[k * N + j])
                            reach[i * N + j] = 1;
        changed = 0;
        for (i = 0; i < D.n; i++) {
            TDef *d = &D.d[i];
            int *cnt, refs = 0;
            if (g->lt[d->x] != 'I' || !reach[d->x * N + d->x])
                continue;
            cnt = (int *)calloc(N, sizeof(int));
            ti_count_refs(g, d->rhs, cnt);
            if (d->bop)
                cnt[d->x]++;
            for (j = 0; j < N; j++)
                if (cnt[j] && (j == d->x || (reach[d->x * N + j] && reach[j * N + d->x])))
                    refs += cnt[j];
            free(cnt);
            if (refs >= 2 || ti_has_mul_shift(d->rhs) || (d->bop && (!strcmp(d->bop, "*") || !strcmp(d->bop, "<<")))) {
                g->lt[d->x] = 'D';
                changed = 1;
            }
        }
    } while (changed);
    free(reach);
    free(D.d);
}

static CExpr gen_expr(MethodGen *g, Node *n, int want);
/* For an argument such as (var buffer = ""): runs the assignment first and returns the variable itself. */
static Node *hoist_asg(MethodGen *g, Node *x) {
    if (x->k == N_ASG && (!strcmp(x->s, "=") || !strcmp(x->s, "=&")) && is_lvalue(g, x->a)) {
        CExpr r = gen_expr(g, x, 0);
        release_result(g, r);
        return x->a;
    }
    return x;
}
/* The expression generator: returns a C expression for node n (and emits any statements needed before it).
   want: 0 when the value is not used (statement context), so the result need not be materialized.
   A big switch over the node kinds; each case follows the same ownership rules (see make_owned). */
static CExpr gen_expr(MethodGen *g, Node *n, int want) {
    char *t;
    int i;
    switch (n->k) {
        /* Numbers are not reference counted: mk() builds the tagged value directly. */
        case N_NUM:
            return make_result(format_alloc("mk(%s)", c_number(n->n)), 0);
        case N_STR:
            return gen_string_expr(g, n);
        /* A name: a local (typed ones are rebuilt from the C number), this, true/false/null, a member of this, a constant... */
        case N_ID:
            if (is_local(g, n->s)) {
                if (local_num_type(g, n->s))
                    return make_result(format_alloc("nk(n_%s)", n->s), 0);
                return make_result(format_alloc("l_%s", n->s), 0);
            }
            if (!strcmp(n->s, "this"))
                return make_result("self", 0);
            if (!strcmp(n->s, "true"))
                return make_result("mk(1.0)", 0);
            if (!strcmp(n->s, "false") || !strcmp(n->s, "null"))
                return make_result("mk(0.0)", 0);
            if (g->cls && class_has_field(g->cls, n->s)) {
                t = new_temp(g);
                emit_line(g, "%s = mget(self, %d);", t, field_id(n->s));
                return make_result(t, 0);
            }
            if (g->cls && class_has_property(g->cls, n->s)) {
                t = new_temp(g);
                emit_line(g, "%s = mgetd(self, %d, -1);", t, field_id(n->s));
                return make_result(t, 1);
            }
            if (g->cls && find_method(g->cls, n->s)) { /* a method name used as a value is a delegate to it, bound to this object */
                t = new_temp(g);
                emit_line(g, "%s = mgetd(self, %d, %d);", t, field_id(n->s), method_id(n->s));
                return make_result(t, 1);
            }
            {
                Node *k = find_constant(n->s);
                if (k)
                    return gen_expr(g, k, want);
            }
            if (g_nmods) { /* a constant defined by an imported module */
                g_native_used = 1;
                t = new_temp(g);
                emit_line(g, "%s = rt_nconst(\"%s\");", t, n->s);
                return make_result(t, 0);
            }
            compile_error(n->line, "undefined variable '%s'", n->s);
            break;
        /* obj.name : read a member or call a property getter */
        case N_MEMBER: {
            CExpr o = gen_expr(g, n->a, 1);
            t = new_temp(g);
            if (any_class_has_property(n->s) || any_class_has_method(n->s)) { /* a property, or a method used as a value (a delegate) */
                emit_line(g, "%s = mgetd(%s, %d, %d);", t, o.e, field_id(n->s), any_class_has_method(n->s) ? method_id(n->s) : -1);
                release_result(g, o);
                return make_result(t, 1);
            }
            if (o.own) {
                emit_line(g, "%s = inc(mget(%s, %d)); dec(%s);", t, o.e, field_id(n->s), o.e);
                return make_result(t, 1);
            }
            emit_line(g, "%s = mget(%s, %d);", t, o.e, field_id(n->s));
            return make_result(t, 0);
        }
        /* a[i] : array element, string character or the overloaded operator[] */
        case N_INDEX: {
            CExpr o = gen_expr(g, n->a, 1), x;
            if (is_native_numeric_expr(g, n->b) && expr_num_type(g, n->b) == 'I') {
                t = new_temp(g);
                emit_line(g, "%s = op_indexi(%s, %s);", t, o.e, gen_numeric_expr(g, n->b));
                release_result(g, o);
                return make_result(t, 1);
            }
            if (!o.own && has_side_effects(n->b))
                o = make_owned_result(g, o);
            x = gen_expr(g, n->b, 1);
            t = new_temp(g);
            emit_line(g, "%s = op_index(%s, %s);", t, o.e, x.e);
            release_result(g, o);
            release_result(g, x);
            return make_result(t, 1);
        }
        /* Calls. The callee decides how: built-in function, method of this class (direct C call, or through the
         method table when a subclass overrides it), delegate in a variable, native module function, or obj.method(). */
        case N_CALL: {
            Node *c = n->a;
            if (c->k == N_ID) {
                if (g->cls && g->cls->bi && is_builtin_function(c->s) && !is_local(g, c->s)) {
                    char *pre = format_alloc("bf_%s(", c->s);
                    return emit_invoke(g, pre, n->list, n->nl);
                }
                if (g->cls && find_method(g->cls, c->s)) {
                    Method *fm = find_method(g->cls, c->s);
                    char *pre;
                    check_call_args(g->cls, fm, n->list, n->nl, n->line);
                    pre = is_overridden_name(c->s) && !fm->st ? format_alloc("call_m(self, %d, ", method_id(c->s)) : format_alloc("m_%s_%s(self, ", method_impl_class(g->cls, fm), c->s);
                    return emit_invoke_m(g, pre, n->list, n->nl, var_param_mask(c->s));
                }
                if (is_local(g, c->s) ||
                    (g->cls && (class_has_field(g->cls, c->s) || class_has_property(g->cls, c->s)))) { /* a variable that holds a delegate */
                    CExpr f = gen_expr(g, c, 1);
                    char *pre;
                    if (!f.own)
                        f = make_owned_result(g, f);
                    pre = format_alloc("rt_dcall(%s, ", f.e);
                    {
                        CExpr r = emit_invoke_m(g, pre, n->list, n->nl, delegate_var_mask(g, n->list, n->nl));
                        release_result(g, f);
                        return r;
                    }
                }
                if (!strcmp(c->s, "CLArg") && n->nl == 0) {
                    t = new_temp(g);
                    emit_line(g, "%s = rt_clarg();", t);
                    return make_result(t, 1);
                }
                if (is_builtin_function(c->s)) {
                    char *pre = format_alloc("bf_%s(", c->s);
                    return emit_invoke(g, pre, n->list, n->nl);
                }
                if (g_nmods)
                    return emit_native_call(g, n);
                compile_error(n->line, "call to unknown function '%s' (is the module imported?)", c->s);
            }
            if (c->k == N_MEMBER) {
                CExpr o;
                char *pre;
                if (c->a->k == N_ID && !is_local(g, c->a->s) && !(g->cls && class_has_field(g->cls, c->a->s))) {
                    Class *sc = find_class(c->a->s);
                    if (sc) { /* Class.method(...) or Class::method(...): a static method */
                        Method *sm = find_method(sc, c->s);
                        if (!sm)
                            compile_error(n->line, "class %s has no method %s", sc->name, c->s);
                        check_call_args(sc, sm, n->list, n->nl, n->line);
                        if (!sm->st) { /* Parent::method(...): that class's own version of an overridden method, on this object */
                            if (!g->cls || !isancestor(sc, g->cls))
                                compile_error(n->line, "%s::%s is not a static method", sc->name, c->s);
                            {
                                char *pre = format_alloc("m_%s_%s(self, ", method_impl_class(sc, sm), c->s);
                                return emit_invoke_m(g, pre, n->list, n->nl, var_param_mask(c->s));
                            }
                        }
                        {
                            char *pre = format_alloc("m_%s_%s(mk(0.0), ", method_impl_class(sc, sm), c->s);
                            return emit_invoke_m(g, pre, n->list, n->nl, var_param_mask(c->s));
                        }
                    }
                    if (!strcmp(c->a->s, "Math") && is_math_function(c->s)) {
                        char *pre = format_alloc("bf_%s(", c->s);
                        return emit_invoke(g, pre, n->list, n->nl);
                    }
                }
                if (c->a->k == N_ID && !strcmp(c->a->s, "this") && g->cls) {
                    Method *tm = find_method(g->cls, c->s);
                    if (tm)
                        check_call_args(g->cls, tm, n->list, n->nl, n->line);
                }
                o = gen_expr(g, c->a, 1);
                if (!o.own && any_has_side_effects(n->list, n->nl))
                    o = make_owned_result(g, o);
                {
                    unsigned rm = var_param_mask(c->s);
                    if (any_class_has_field(c->s) || any_class_has_property(c->s)) {
                        pre = format_alloc("call_m2(%s, %d, %d, ", o.e, method_id(c->s), field_id(c->s));
                        rm |= delegate_var_mask(g, n->list, n->nl);
                    } /* the field may hold a delegate */
                    else
                        pre = format_alloc("call_m(%s, %d, ", o.e, method_id(c->s));
                    {
                        CExpr r = emit_invoke_m(g, pre, n->list, n->nl, rm);
                        release_result(g, o);
                        return r;
                    }
                }
            }
            { /* any other expression that evaluates to a delegate: a[i](...), f()(...), (function(){...})(...) */
                CExpr f = gen_expr(g, c, 1);
                char *pre;
                if (!f.own)
                    f = make_owned_result(g, f);
                pre = format_alloc("rt_dcall(%s, ", f.e);
                {
                    CExpr r = emit_invoke_m(g, pre, n->list, n->nl, delegate_var_mask(g, n->list, n->nl));
                    release_result(g, f);
                    return r;
                }
            }
        }
        /* an anonymous function: a closure object over the method that was generated for it */
        case N_FUNC: {
            if (!g->cls)
                compile_error(n->line, "an anonymous function must be inside a class");
            t = new_temp(g);
            emit_line(g, "%s = mkdel(self, m_%s_%s);", t, g->cls->name, n->s);
            return make_result(t, 1);
        }
        /* new Class(args): allocate, run member initializers, call the constructor */
        case N_NEW: {
            Class *c = find_class(n->s);
            if (!c)
                compile_error(n->line, "unknown class '%s'", n->s);
            {
                Method *cm = find_method(c, c->name);
                if (cm)
                    check_call_args(c, cm, n->list, n->nl, n->line);
            }
            {
                char *pre = format_alloc("new_%s(", n->s);
                emit_line(g, "gc_maybe();");
                return emit_invoke_m(g, pre, n->list, n->nl, var_param_mask(n->s));
            }
        }
        /* ! - + ~ delete typeof classof length value await */
        case N_UN: {
            const char *op = n->s;
            if (!strcmp(op, "delete")) {
                if (n->a->k == N_INDEX) {
                    CExpr o = gen_expr(g, n->a->a, 1), x;
                    if (!o.own && has_side_effects(n->a->b))
                        o = make_owned_result(g, o);
                    x = gen_expr(g, n->a->b, 1);
                    emit_line(g, "op_delete(%s, %s);", o.e, x.e);
                    release_result(g, o);
                    release_result(g, x);
                    return make_result(0, 0);
                }
                if (n->a->k == N_ID && !strcmp(n->a->s, "this") && !is_local(g, "this"))
                    return make_result(0, 0); /* delete this: the object is freed when its last reference goes away */
                if (n->a->k == N_ID && is_local(g, n->a->s)) {
                    emit_line(g, "dec(l_%s); l_%s = mk(0.0);", n->a->s, n->a->s);
                    return make_result(0, 0);
                }
                if (n->a->k == N_ID || n->a->k == N_MEMBER) { /* a member or any other variable: it becomes 0 (its value is released) */
                    Node *z = new_node(N_NUM, n->line), *as = new_node(N_ASG, n->line);
                    z->n = 0;
                    as->s = "=";
                    as->a = n->a;
                    as->b = z;
                    {
                        CExpr r = gen_expr(g, as, 0);
                        release_result(g, r);
                    }
                    return make_result(0, 0);
                }
                compile_error(n->line, "delete is supported only on variables and array elements");
            }
            if (is_native_numeric_expr(g, n)) {
                t = new_temp(g);
                emit_line(g, "%s = nk(%s);", t, gen_numeric_expr(g, n));
                return make_result(t, 0);
            }
            {
                CExpr a = gen_expr(g, n->a, 1);
                t = new_temp(g);
                if (!strcmp(op, "!")) {
                    if (g_ovhas[overload_by_symbol("!")])
                        emit_line(g, "%s = %s.t == T_O ? (ov_has(%s, OV_NOT) ? ov_un(OV_NOT, %s) : mk(0.0)) : mk((double)!truthy(%s));", t, a.e,
                             a.e, a.e, a.e);
                    else
                        emit_line(g, "%s = mk((double)!truthy(%s));", t, a.e);
                } else if (!strcmp(op, "-"))
                    emit_line(g, "%s = op_neg(%s);", t, a.e);
                else if (!strcmp(op, "+"))
                    emit_line(g, "%s = mk(nl(%s));", t, a.e);
                else if (!strcmp(op, "~"))
                    emit_line(g, "%s = op_com(%s);", t, a.e);
                else if (!strcmp(op, "value"))
                    emit_line(g, "%s = op_value(%s);", t, a.e);
                else if (!strcmp(op, "typeof"))
                    emit_line(g, "%s = op_typeof(%s);", t, a.e);
                else if (!strcmp(op, "classof"))
                    emit_line(g, "%s = op_classof(%s);", t, a.e);
                else if (!strcmp(op, "length"))
                    emit_line(g, "%s = op_len(%s);", t, a.e);
                else if (!strcmp(op, "await")) {
                    emit_line(g, "%s = co_await(%s);", t, a.e);
                    g->hasawait = 1;
                    g_async = 1;
                } else
                    compile_error(n->line, "unsupported unary operator '%s'", op);
                release_result(g, a);
                return make_result(t, !(!strcmp(op, "!") || !strcmp(op, "-") || !strcmp(op, "+") || !strcmp(op, "~") || !strcmp(op, "value") ||
                                !strcmp(op, "length")) ||
                                  1);
            }
        }
        /* ++x --x x++ x-- (typed locals are changed in place) */
        case N_PRE:
        case N_POST: {
            LValue l;
            if (n->a->k == N_ID && is_local(g, n->a->s) && local_num_type(g, n->a->s)) {
                const char *o2 = !strcmp(n->s, "++") ? "++" : "--";
                if (n->k == N_POST && want) {
                    t = new_temp(g);
                    emit_line(g, "%s = nk(n_%s); n_%s%s;", t, n->a->s, n->a->s, o2);
                    return make_result(t, 0);
                }
                emit_line(g, "n_%s%s;", n->a->s, o2);
                return want ? make_result(format_alloc("nk(n_%s)", n->a->s), 0) : make_result(0, 0);
            }
            l = gen_lvalue(g, n->a);
            CExpr cu = lvalue_load(g, &l);
            char *nv, *old = 0;
            int pre = (n->k == N_PRE);
            const char *op = !strcmp(n->s, "++") ? "+" : "-";
            int oi = *op == '+' ? overload_by_symbol("++") : overload_by_symbol("--");
            char *ovr = 0;
            if (g_ovhas[oi]) { /* an object with operator++ / operator--: it is called, the variable is not changed */
                ovr = new_temp(g);
                emit_line(g, "if (%s.t == T_O) { %s = ov_un(OV_%s, %s);%s } else {", cu.e, ovr, OVD[oi].mn, cu.e,
                     cu.own ? format_alloc(" dec(%s);", cu.e) : "");
                g->ind++;
            }
            if (!pre && want) {
                old = new_temp(g);
                emit_line(g, "%s = mk(nl(%s));", old, cu.e);
            }
            nv = new_temp(g);
            if (*op == '+') { /* x++ on a string removes its first character (as in the interpreter) */
                emit_line(g, "if (%s.t == T_S) %s = str_tail(%s); else {", cu.e, nv, cu.e);
                g->ind++;
                emit_arith(g, nv, op, cu.e, "mk(1.0)", n->line);
                g->ind--;
                emit_line(g, "}");
            } else
                emit_arith(g, nv, op, cu.e, "mk(1.0)", n->line);
            if (cu.own)
                emit_line(g, "dec(%s);", cu.e);
            if (ovr) {
                if (pre)
                    emit_line(g, "%s = inc(%s);", ovr, nv);
                else
                    emit_line(g, "%s = %s;", ovr, want ? old : "mk(0.0)");
                lvalue_store(g, &l, nv);
                g->ind--;
                emit_line(g, "}");
                lvalue_release(g, &l);
                return make_result(ovr, 1);
            }
            if (pre && want) {
                char *r = new_temp(g);
                emit_line(g, "%s = inc(%s);", r, nv);
                lvalue_store(g, &l, nv);
                lvalue_release(g, &l);
                return make_result(r, 1);
            }
            lvalue_store(g, &l, nv);
            lvalue_release(g, &l);
            if (!pre && want)
                return make_result(old, 0);
            return make_result(0, 0);
        }
        /* Binary operators. && || ?? short-circuit, arithmetic uses the typed fast path when both sides are numbers,
         the rest calls the runtime (which also handles strings, arrays and operator overloading). */
        case N_BIN: {
            const char *op = n->s;
            if (is_native_numeric_expr(g, n)) {
                t = new_temp(g);
                emit_line(g, "%s = nk(%s);", t, gen_numeric_expr(g, n));
                return make_result(t, 0);
            }
            if ((!strcmp(op, "&&") || !strcmp(op, "||")) && g_ovhas[overload_by_symbol(op)]) {
                int oi = overload_by_symbol(op), isand = !strcmp(op, "&&");
                CExpr a = gen_expr(g, n->a, 1);
                char *cc = format_alloc("c%d", ++g->nc);
                a = make_owned_result(g, a);
                t = new_temp(g);
                emit_line(g, "if (ov_has(%s, OV_%s)) {", a.e, OVD[oi].mn);
                g->ind++;
                {
                    RefOperand ro;
                    CExpr b = ref_operand(g, &ro, op, n->b);
                    ref_begin(g, &ro);
                    emit_line(g, "%s = ov_bin(OV_%s, %s, %s);", t, OVD[oi].mn, a.e, b.e);
                    ref_end(g, &ro);
                    release_result(g, b);
                    ref_release(g, &ro);
                }
                g->ind--;
                emit_line(g, "} else {");
                g->ind++;
                emit_line(g, "int %s = truthy(%s);", cc, a.e);
                if (isand) {
                    emit_line(g, "if (%s) {", cc);
                } else
                    emit_line(g, "if (!%s) {", cc);
                g->ind++;
                {
                    char *b = gen_condition(g, n->b);
                    emit_line(g, "%s = %s;", cc, b);
                }
                g->ind--;
                emit_line(g, "}");
                emit_line(g, "%s = mk((double)%s);", t, cc);
                g->ind--;
                emit_line(g, "}");
                release_result(g, a);
                return make_result(t, 1);
            }
            if (!strcmp(op, "&&") || !strcmp(op, "||")) {
                char *c = gen_condition(g, n);
                t = new_temp(g);
                emit_line(g, "%s = mk((double)%s);", t, c);
                return make_result(t, 0);
            }
            if (!strcmp(op, "??")) {
                CExpr a = gen_expr(g, n->a, 1), b;
                t = new_temp(g);
                emit_line(g, "if (truthy(%s)) {", a.e);
                g->ind++;
                emit_line(g, "%s = %s;", t, a.own ? a.e : format_alloc("inc(%s)", a.e));
                g->ind--;
                emit_line(g, "} else {");
                g->ind++;
                if (a.own)
                    emit_line(g, "dec(%s);", a.e);
                b = gen_expr(g, n->b, 1);
                emit_line(g, "%s = %s;", t, make_owned(g, b));
                g->ind--;
                emit_line(g, "}");
                return make_result(t, 1);
            }
            {
                CExpr a = gen_expr(g, n->a, 1), b;
                RefOperand ro;
                if (!a.own && (has_side_effects(n->b) || operator_takes_var(op)))
                    a = make_owned_result(g, a);
                b = ref_operand(g, &ro, op, n->b);
                t = new_temp(g);
                ref_begin(g, &ro);
                if (relational_macro(op)) /* an operator of a class gives its own value (not 0 / 1) when the comparison is used as a value */
                    emit_line(g, "%s = %s.t == T_O ? relv(REL_%s, %s, %s) : mk((double)%s(%s, %s));", t, a.e, relational_macro(op), a.e, b.e,
                        relational_macro(op), a.e, b.e);
                else
                    emit_arith(g, t, op, a.e, b.e, n->line);
                ref_end(g, &ro);
                release_result(g, a);
                release_result(g, b);
                ref_release(g, &ro);
                return make_result(t, 1);
            }
        }
        /* Assignment and compound assignment (=  =&  +=  ...). Typed locals assign native numbers; =& assigns by reference. */
        case N_ASG: {
            LValue l;
            char *v, *res = 0;
            if (n->a->k == N_ID && is_local(g, n->a->s) && local_num_type(g, n->a->s) && strcmp(n->s, "=&")) { /* a typed local */
                int ty = local_num_type(g, n->a->s);
                Node *rhs = n->b;
                if (strcmp(n->s, "=")) {
                    size_t k = strlen(n->s) - 1;
                    char *op = (char *)xmalloc(k + 1);
                    memcpy(op, n->s, k);
                    op[k] = 0;
                    rhs = new_node(N_BIN, n->line);
                    rhs->s = op;
                    rhs->a = n->a;
                    rhs->b = n->b;
                }
                if (is_native_numeric_expr(g, rhs))
                    emit_line(g, "n_%s = (%s)(%s);", n->a->s, ty == 'I' ? "long long" : "double", gen_numeric_expr(g, rhs));
                else {
                    CExpr r = gen_expr(g, rhs, 1);
                    emit_line(g, "n_%s = (%s)(%s).u.n;", n->a->s, ty == 'I' ? "long long" : "double", r.e);
                    release_result(g, r);
                }
                return want ? make_result(format_alloc("nk(n_%s)", n->a->s), 0) : make_result(0, 0);
            }
            if (!want && !g->nofast && !strcmp(n->s, "=") && n->a->k == N_INDEX && n->a->a->k == N_ID && is_local(g, n->a->a->s) &&
                !local_num_type(g, n->a->a->s) && is_native_numeric_expr(g, n->a->b) && expr_num_type(g, n->a->b) == 'I' &&
                is_native_numeric_expr(g, n->b)) { /* flags[i] = number: in-place store when the element is a plain number */
                emit_line(g, "if (!arr_setn(l_%s, %s, nk(%s))) {", n->a->a->s, gen_numeric_expr(g, n->a->b), gen_numeric_expr(g, n->b));
                g->ind++;
                g->nofast = 1;
                {
                    CExpr r = gen_expr(g, n, 0);
                    release_result(g, r);
                }
                g->nofast = 0;
                g->ind--;
                emit_line(g, "}");
                return make_result(0, 0);
            }
            if (n->a->k ==
                N_CALL) { /* f() = x: the returned object may have operator= (or operator+= ...); the result is only used for that */
                int pl = !strcmp(n->s, "=") || !strcmp(n->s, "=&");
                int oi = pl ? (!strcmp(n->s, "=") ? OVIDX_ASG : -1) : overload_by_symbol(n->s);
                RefOperand ro;
                CExpr cu = gen_expr(g, n->a, 1), b;
                char op[4];
                size_t k = strlen(n->s) - 1;
                if (!cu.own)
                    cu = make_owned_result(g, cu);
                b = ref_operand(g, &ro, n->s, n->b);
                res = new_temp(g);
                ref_begin(g, &ro);
                if (pl) {
                    if (oi >= 0 && g_ovhas[oi]) {
                        emit_line(g, "if (ov_has(%s, OV_ASG)) %s = ov_bin(OV_ASG, %s, %s); else %s = inc(%s);", cu.e, res, cu.e, b.e, res, b.e);
                    } else
                        emit_line(g, "%s = inc(%s);", res, b.e);
                } else {
                    memcpy(op, n->s, k);
                    op[k] = 0;
                    if (oi >= 0 && g_ovhas[oi]) {
                        emit_line(g, "if (%s.t == T_O) %s = ov_bin(OV_%s, %s, %s); else {", cu.e, res, OVD[oi].mn, cu.e, b.e);
                        g->ind++;
                        emit_arith(g, res, op, cu.e, b.e, n->line);
                        g->ind--;
                        emit_line(g, "}");
                    } else
                        emit_arith(g, res, op, cu.e, b.e, n->line);
                }
                ref_end(g, &ro);
                release_result(g, cu);
                release_result(g, b);
                ref_release(g, &ro);
                return make_result(res, 1);
            }
            l = gen_lvalue(g, n->a);
            int plain = !strcmp(n->s, "=") || !strcmp(n->s, "=&"); /* =& is = that ignores operator= */
            l.plain = plain;
            int ovi = plain ? (!strcmp(n->s, "=") && !(n->a->k == N_ID && n->a->n == 1) ? OVIDX_ASG : -1) : overload_by_symbol(n->s);
            if (plain) {
                RefOperand ro;
                CExpr r = ref_operand(g, &ro, ovi >= 0 ? n->s : "", n->b);
                v = make_owned(g, r);
                if (ovi >= 0 && g_ovhas[ovi]) { /* the variable holds an object that has operator=: call it instead of assigning */
                    CExpr cu = lvalue_load(g, &l);
                    res = new_temp(g);
                    emit_line(g, "if (ov_has(%s, OV_ASG)) {", cu.e);
                    g->ind++;
                    ref_begin(g, &ro);
                    emit_line(g, "%s = ov_bin(OV_ASG, %s, %s); dec(%s);", res, cu.e, v, v);
                    ref_end(g, &ro);
                    g->ind--;
                    emit_line(g, "} else {");
                    g->ind++;
                    emit_line(g, "%s = %s;", res, want ? format_alloc("inc(%s)", v) : "mk(0.0)");
                    lvalue_store(g, &l, v);
                    g->ind--;
                    emit_line(g, "}");
                    release_result(g, cu);
                    lvalue_release(g, &l);
                    ref_release(g, &ro);
                    return make_result(res, 1);
                }
            } else {
                RefOperand ro;
                CExpr cu, b;
                char *place = 0, *append = 0;
                char op[4];
                size_t k = strlen(n->s) - 1;
                memcpy(op, n->s, k);
                op[k] = 0;
                b = ref_operand(g, &ro, n->s, n->b);
                if (!b.own && (l.dyn || (l.kind == LV_IDX && operator_is_overloaded("[]")))) /* reading the target can run code of the program */
                    b = make_owned_result(g, b);
                cu = lvalue_load(g, &l); /* after the right side, which can change it, as in the interpreter */
                v = new_temp(g);
                if (!strcmp(op, "+"))
                    append = string_append_test(&l, cu, b, &place);
                if (ovi >= 0 && g_ovhas[ovi]) { /* an object with operator+= (...): the variable is not changed */
                    res = new_temp(g);
                    if (append)
                        emit_line(g, "if (%s) %s = %s; else", append, res, want ? format_alloc("inc(*%s)", place) : "mk(0.0)");
                    emit_line(g, "if (%s.t == T_O) {", cu.e);
                    g->ind++;
                    ref_begin(g, &ro);
                    emit_line(g, "%s = ov_bin(OV_%s, %s, %s);", res, OVD[ovi].mn, cu.e, b.e);
                    ref_end(g, &ro);
                    g->ind--;
                    emit_line(g, "} else {");
                    g->ind++;
                    emit_arith(g, v, op, cu.e, b.e, n->line);
                    emit_line(g, "%s = %s;", res, want ? format_alloc("inc(%s)", v) : "mk(0.0)");
                    lvalue_store(g, &l, v);
                    g->ind--;
                    emit_line(g, "}");
                    release_result(g, cu);
                    release_result(g, b);
                    lvalue_release(g, &l);
                    ref_release(g, &ro);
                    return make_result(res, 1);
                }
                if (append) {
                    if (want)
                        res = new_temp(g);
                    if (want)
                        emit_line(g, "if (%s) %s = inc(*%s); else {", append, res, place);
                    else
                        emit_line(g, "if (!%s) {", append);
                    g->ind++;
                    emit_arith(g, v, op, cu.e, b.e, n->line);
                    if (want)
                        emit_line(g, "%s = inc(%s);", res, v);
                    lvalue_store(g, &l, v);
                    g->ind--;
                    emit_line(g, "}");
                    release_result(g, cu);
                    release_result(g, b);
                    lvalue_release(g, &l);
                    return want ? make_result(res, 1) : make_result(0, 0);
                }
                emit_arith(g, v, op, cu.e, b.e, n->line);
                release_result(g, cu);
                release_result(g, b);
            }
            if (want) {
                res = new_temp(g);
                emit_line(g, "%s = inc(%s);", res, v);
            }
            lvalue_store(g, &l, v);
            lvalue_release(g, &l);
            return want ? make_result(res, 1) : make_result(0, 0);
        }
        /* [a, b, ...] and [key => value, ...] literals */
        case N_ARR: {
            t = new_temp(g);
            emit_line(g, "gc_maybe();");
            emit_line(g, "%s = arr_lit();", t);
            for (i = 0; i < n->nl; i++) {
                Node *it = n->list[i];
                if (it->a) {
                    CExpr k = gen_expr(g, it->a, 1), v = gen_expr(g, it->b, 1);
                    char *vo = make_owned(g, v);
                    emit_line(g, "arr_addk(%s, %s, %s);", t, k.e, vo);
                    release_result(g, k);
                } else {
                    CExpr v = gen_expr(g, it->b, 1);
                    emit_line(g, "arr_add(%s, %s);", t, make_owned(g, v));
                }
            }
            return make_result(t, 1);
        }
        /* c ? a : b : an if / else around the two sides; only the chosen one is evaluated */
        case N_COND: {
            Node *side[2];
            char *c;
            if (want && is_native_numeric_expr(g, n)) {
                t = new_temp(g);
                emit_line(g, "%s = nk(%s);", t, gen_numeric_expr(g, n));
                return make_result(t, 0);
            }
            side[0] = n->b;
            side[1] = NC(n);
            c = gen_condition(g, n->a);
            t = want ? new_temp(g) : 0;
            emit_line(g, "if (%s) {", c);
            for (i = 0; i < 2; i++) {
                CExpr r;
                g->ind++;
                r = gen_expr(g, side[i], want);
                if (want)
                    emit_line(g, "%s = %s;", t, make_owned(g, r));
                else
                    release_result(g, r);
                g->ind--;
                emit_line(g, i ? "}" : "} else {");
            }
            return want ? make_result(t, 1) : make_result(0, 0);
        }
        /* a, b : evaluate a, release it, result is b */
        case N_COMMA: {
            CExpr a = gen_expr(g, n->a, 0);
            release_result(g, a);
            return gen_expr(g, n->b, want);
        }
        default:
            break;
    }
    compile_error(n->line, "unsupported expression");
    return make_result(0, 0);
}

/* returns the name of a C int holding the truth value of n */
static char *gen_condition(MethodGen *g, Node *n) {
    char *c = format_alloc("c%d", ++g->nc);
    if (is_native_numeric_expr(g, n)) {
        emit_line(g, "int %s = (%s) != 0;", c, gen_numeric_expr(g, n));
        return c;
    }
    if (n->k == N_INDEX && is_native_numeric_expr(g, n->b) && expr_num_type(g, n->b) == 'I') {
        CExpr o = gen_expr(g, n->a, 1);
        emit_line(g, "int %s = arr_truthi(%s, %s);", c, o.e, gen_numeric_expr(g, n->b));
        release_result(g, o);
        return c;
    }
    if (n->k == N_BIN && relational_macro(n->s)) {
        CExpr a = gen_expr(g, n->a, 1), b;
        RefOperand ro;
        if (!a.own && (has_side_effects(n->b) || operator_takes_var(n->s)))
            a = make_owned_result(g, a);
        b = ref_operand(g, &ro, n->s, n->b);
        if (ro.on)
            emit_line(g, "int %s;", c);
        ref_begin(g, &ro);
        emit_line(g, "%s%s = %s(%s, %s);", ro.on ? "" : "int ", c, relational_macro(n->s), a.e, b.e);
        ref_end(g, &ro);
        release_result(g, a);
        release_result(g, b);
        ref_release(g, &ro);
        return c;
    }
    if (n->k == N_UN && !strcmp(n->s, "!") && !g_ovhas[overload_by_symbol("!")]) {
        char *x = gen_condition(g, n->a);
        emit_line(g, "int %s = !%s;", c, x);
        return c;
    }
    if (n->k == N_BIN && !strcmp(n->s, "&&") && !g_ovhas[overload_by_symbol("&&")]) {
        char *a = gen_condition(g, n->a), *b;
        emit_line(g, "int %s = %s;", c, a);
        emit_line(g, "if (%s) {", c);
        g->ind++;
        b = gen_condition(g, n->b);
        emit_line(g, "%s = %s;", c, b);
        g->ind--;
        emit_line(g, "}");
        return c;
    }
    if (n->k == N_BIN && !strcmp(n->s, "||") && !g_ovhas[overload_by_symbol("||")]) {
        char *a = gen_condition(g, n->a), *b;
        emit_line(g, "int %s = %s;", c, a);
        emit_line(g, "if (!%s) {", c);
        g->ind++;
        b = gen_condition(g, n->b);
        emit_line(g, "%s = %s;", c, b);
        g->ind--;
        emit_line(g, "}");
        return c;
    }
    {
        CExpr r = gen_expr(g, n, 1);
        emit_line(g, "int %s = truthy(%s);", c, r.e);
        release_result(g, r);
    }
    return c;
}

/* at the end of a method: locals are released; a var parameter is handed back to the caller instead (argv[i], flagged in argv[argc]) */
static void emit_method_cleanup(MethodGen *g) {
    int i, j;
    if (g_trace)
        emit_line(g, "FLEAVE();");
    for (i = 0; i < g->nloc; i++) {
        int pi = -1;
        if (g->meth)
            for (j = 0; j < g->meth->np; j++)
                if (g->meth->params[j].ref && !strcmp(g->meth->params[j].name, g->loc[i]))
                    pi = j;
        if (g->lt && g->lt[i])
            continue;
        if (pi < 0)
            emit_line(g, "dec(l_%s);", g->loc[i]);
        else
            emit_line(g, "if (argc > %d) { argv[%d] = l_%s; argv[argc].t |= %d; } else dec(l_%s);", pi, pi, g->loc[i], 1 << pi, g->loc[i]);
    }
}
/* Adds a local to the method (once). */
static void add_local(MethodGen *g, const char *s) {
    if (is_local(g, s))
        return;
    g->loc = (char **)realloc(g->loc, (g->nloc + 1) * sizeof(char *));
    g->loc[g->nloc++] = arena_strdup(s);
}
/* Finds every 'var' declaration and catch variable of the body: Concept locals have function scope. */
static void collect_locals(MethodGen *g, Node *n) {
    int i;
    if (!n)
        return;
    if (n->k == S_VAR)
        for (i = 0; i < n->nl; i++)
            add_local(g, n->list[i]->s);
    if (n->k == N_ID && n->n == 1)
        add_local(g, n->s); /* var declared inside an expression */
    if (n->k == S_TRY) {
        add_local(g, n->s);
        g->hastry = 1;
    }
    if (n->k == N_STR || n->k >= N_UN || n->k >= S_VAR || n->k == N_MEMBER || n->k == N_INDEX || n->k == N_CALL || n->k == N_NEW) {
        collect_locals(g, n->a);
        collect_locals(g, n->b);
        collect_locals(g, NC(n));
        collect_locals(g, ND(n));
        for (i = 0; i < n->nl; i++)
            collect_locals(g, n->list[i]);
    }
}

/* The statement generator. Emits the C for one statement; also tracks line numbers (for runtime error messages),
   loops (break/continue targets), try blocks and await points. */
static void gen_stmt(MethodGen *g, Node *n) {
    int i;
    g->nt = 0;
    if (g_trace && n->k != S_BLOCK && n->line &&
        !((n->k == S_EXPR && stmt_cannot_fail(g, n->a)) || (n->k == S_VAR && n->nl == 1 && local_num_type(g, n->list[0]->s) &&
                                                     (!n->list[0]->a || (is_native_numeric_expr(g, n->list[0]->a) && !has_division(n->list[0]->a))))))
        emit_line(g, "FLN(%d);", n->line);
    switch (n->k) {
        case S_BLOCK:
            emit_line(g, "{");
            g->ind++;
            for (i = 0; i < n->nl; i++)
                gen_stmt(g, n->list[i]);
            g->ind--;
            emit_line(g, "}");
            break;
        /* var declarations: locals are declared at the top of the C function; here only the initializers run */
        case S_VAR:
            for (i = 0; i < n->nl; i++) {
                Node *it = n->list[i];
                if (it->a && local_num_type(g, it->s)) {
                    Node *as = new_node(N_ASG, it->line), *id = new_node(N_ID, it->line);
                    id->s = it->s;
                    as->s = "=";
                    as->a = id;
                    as->b = it->a;
                    {
                        CExpr r = gen_expr(g, as, 0);
                        release_result(g, r);
                    }
                    g->nt = 0;
                } else if (it->a) {
                    CExpr r = gen_expr(g, it->a, 1);
                    char *v = make_owned(g, r);
                    emit_line(g, "{ V o_ = l_%s; l_%s = %s; dec(o_); }", it->s, it->s, v);
                    g->nt = 0;
                }
            }
            break;
        case S_EXPR: {
            CExpr r = gen_expr(g, n->a, 0);
            release_result(g, r);
            break;
        }
        /* echo expr; prints the converted value */
        case S_ECHO:
            for (i = 0; i < n->nl; i++) {
                CExpr r = gen_expr(g, n->list[i], 1);
                emit_line(g, "rt_echo(%s);", r.e);
                release_result(g, r);
                g->nt = 0;
            }
            emit_line(g, "rt_flush();");
            break;
        case S_IF: {
            char *c = gen_condition(g, n->a);
            emit_line(g, "if (%s) {", c);
            g->ind++;
            gen_stmt(g, n->b);
            g->ind--;
            if (NC(n)) {
                emit_line(g, "} else {");
                g->ind++;
                gen_stmt(g, NC(n));
                g->ind--;
            }
            emit_line(g, "}");
            break;
        }
        /* while: for (;;) { if (!cond) break; body } so that the condition can need statements to be evaluated */
        case S_WHILE: {
            char *c;
            emit_line(g, "for (;;) {");
            g->ind++;
            if (g_trace)
                emit_line(g, "FLN(%d);", n->line);
            c = gen_condition(g, n->a);
            emit_line(g, "if (!%s) break;", c);
            g->loops[g->nloops].cont = 0;
            g->loops[g->nloops].used = 0;
            g->loops[g->nloops].ntry = g->ntry;
            g->loops[g->nloops].sw = 0;
            g->nloops++;
            gen_stmt(g, n->b);
            g->nloops--;
            g->ind--;
            emit_line(g, "}");
            break;
        }
        case S_DO: {
            Loop *lp;
            char *c;
            emit_line(g, "for (;;) {");
            g->ind++;
            lp = &g->loops[g->nloops++];
            lp->cont = format_alloc("Lc%d", ++g->nlab);
            lp->used = 0;
            lp->ntry = g->ntry;
            lp->sw = 0;
            gen_stmt(g, n->a);
            if (lp->used)
                emit_line(g, "%s:;", lp->cont);
            g->nloops--;
            g->nt = 0;
            if (g_trace)
                emit_line(g, "FLN(%d);", n->line);
            c = gen_condition(g, n->b);
            emit_line(g, "if (!%s) break;", c);
            g->ind--;
            emit_line(g, "}");
            break;
        }
        case S_FOR: {
            Loop *lp;
            char *c;
            emit_line(g, "{");
            g->ind++;
            if (n->a)
                gen_stmt(g, n->a);
            emit_line(g, "for (;;) {");
            g->ind++;
            g->nt = 0;
            if (g_trace && !(n->b && is_native_numeric_expr(g, n->b) && !has_division(n->b)))
                emit_line(g, "FLN(%d);", n->line);
            if (n->b) {
                c = gen_condition(g, n->b);
                emit_line(g, "if (!%s) break;", c);
            }
            lp = &g->loops[g->nloops++];
            lp->cont = format_alloc("Lc%d", ++g->nlab);
            lp->used = 0;
            lp->ntry = g->ntry;
            lp->sw = 0;
            gen_stmt(g, ND(n));
            if (lp->used)
                emit_line(g, "%s:;", lp->cont);
            g->nloops--;
            g->nt = 0;
            if (NC(n)) {
                CExpr r = gen_expr(g, NC(n), 0);
                release_result(g, r);
            }
            g->ind--;
            emit_line(g, "}");
            g->ind--;
            emit_line(g, "}");
            break;
        }
        /* return: release the locals (var parameters are handed back to the caller), leave the try frames, return the value */
        case S_RET:
            if (n->a && n->a->k == N_COND) { /* return c ? a : b; is two returns (operator [] hands out the place itself) */
                Node *s = new_node(S_IF, n->line), *yes = new_node(S_RET, n->line), *no = new_node(S_RET, n->line);
                yes->a = n->a->b;
                no->a = NC(n->a);
                s->a = n->a->a;
                s->b = yes;
                ((NodeX *)s)->c = no;
                gen_stmt(g, s);
                break;
            }
            if (n->a) {
                char *v;
                if (g->meth && !strcmp(g->meth->name, "__op_IDX") && is_lvalue(g, n->a) && !(n->a->k == N_ID && is_local(g, n->a->s))) {
                    /* operator [] returning a member or an array element: when it is called for obj[i] = v, the place is recorded so
                       that the value is stored there (the interpreter returns the variable itself) */
                    LValue l = gen_lvalue(g, n->a);
                    CExpr r;
                    if (l.kind == LV_MEM)
                        emit_line(g, "if (want_ref_) rt_ref_mem(%s, %d, %d);", l.obj, l.fid, l.dyn);
                    else if (l.kind == LV_IDX)
                        emit_line(g, "if (want_ref_) rt_ref_idx(%s, %s);", l.obj, l.idx);
                    r = lvalue_load(g, &l);
                    v = make_owned(g, r);
                    lvalue_release(g, &l);
                } else {
                    CExpr r = gen_expr(g, n->a, 1);
                    v = make_owned(g, r);
                }
                emit_line(g, "{ V rv_ = %s;", v);
                g->ind++;
                if (g->ntry)
                    emit_line(g, "g_try = tf%d.prev;", g->trys[0]);
                emit_method_cleanup(g);
                emit_line(g, "return rv_;");
                g->ind--;
                emit_line(g, "}");
            } else {
                emit_line(g, "{");
                g->ind++;
                if (g->ntry)
                    emit_line(g, "g_try = tf%d.prev;", g->trys[0]);
                emit_method_cleanup(g);
                emit_line(g, "return mk(0.0);");
                g->ind--;
                emit_line(g, "}");
            }
            break;
        case S_BRK:
            if (!g->nloops)
                compile_error(n->line, "break outside a loop");
            if (g->ntry > g->loops[g->nloops - 1].ntry)
                emit_line(g, "g_try = tf%d.prev;", g->trys[g->loops[g->nloops - 1].ntry]);
            emit_line(g, "break;");
            break;
        /* continue: goto the loop's continue label (a switch in between is not a loop) */
        case S_CONT: {
            int li = g->nloops - 1;
            while (li >= 0 && g->loops[li].sw)
                li--; /* a switch is not a loop */
            if (li < 0)
                compile_error(n->line, "continue outside a loop");
            if (g->ntry > g->loops[li].ntry)
                emit_line(g, "g_try = tf%d.prev;", g->trys[g->loops[li].ntry]);
            if (g->loops[li].cont) {
                g->loops[li].used = 1;
                emit_line(g, "goto %s;", g->loops[li].cont);
            } else
                emit_line(g, "continue;");
            break;
        }
        /* try/catch with setjmp/longjmp: a frame (tf<N>) is pushed on g_try; throw longjmps back and stores the exception in the catch variable */
        case S_TRY: {
            int id = ++g->nlab;
            emit_line(g, "{ TryF tf%d; tf%d.prev = g_try; tf%d.sp = g_sp; tf%d.rd = g_rdepth; g_try = &tf%d;", id, id, id, id, id);
            g->ind++;
            emit_line(g, "if (!setjmp(tf%d.jb)) {", id);
            g->ind++;
            g->trys[g->ntry++] = id;
            gen_stmt(g, n->a);
            g->ntry--;
            emit_line(g, "g_try = tf%d.prev;", id);
            g->ind--;
            emit_line(g, "} else {");
            g->ind++;
            emit_line(g, "g_try = tf%d.prev; g_sp = tf%d.sp;", id, id);
            emit_line(g, "{ V o_ = l_%s; l_%s = g_exc; g_exc = mk(0.0); dec(o_); }", n->s, n->s);
            gen_stmt(g, n->b);
            g->ind--;
            emit_line(g, "}");
            g->ind--;
            emit_line(g, "}");
            break;
        }
        case S_THROW: {
            CExpr r = gen_expr(g, n->a, 1);
            char *v = make_owned(g, r);
            emit_line(g, "rt_throw(%s);", v);
            break;
        }
        /* switch: the case values are compared in order into sel<N>, then the bodies run from that case on (fall-through, as in C) */
        case S_SWITCH: {
            int id = ++g->nlab, i, def = -1;
            CExpr sv = gen_expr(g, n->a, 1);
            char *sw = make_owned(g, sv);
            emit_line(g, "{ V sw%d = %s; int sel%d = -1;", id, sw, id);
            g->ind++;
            g->nt = 0;
            for (i = 0; i < n->nl; i++) {
                Node *it = n->list[i];
                if (!it->a) {
                    def = i;
                    continue;
                }
                emit_line(g, "if (sel%d < 0) {", id);
                g->ind++;
                {
                    CExpr c = gen_expr(g, it->a, 1);
                    emit_line(g, "if (EQ(sw%d, %s)) sel%d = %d;", id, c.e, id, i);
                    release_result(g, c);
                }
                g->nt = 0;
                g->ind--;
                emit_line(g, "}");
            }
            emit_line(g, "if (sel%d < 0) sel%d = %d;", id, id, def >= 0 ? def : n->nl);
            emit_line(g, "dec(sw%d);", id);
            emit_line(g, "switch (sel%d) {", id);
            g->loops[g->nloops].cont = 0;
            g->loops[g->nloops].used = 0;
            g->loops[g->nloops].ntry = g->ntry;
            g->loops[g->nloops].sw = 1;
            g->nloops++;
            for (i = 0; i < n->nl; i++) {
                emit_line(g, "case %d: {", i);
                g->ind++;
                gen_stmt(g, n->list[i]->b);
                g->ind--;
                emit_line(g, "}");
            }
            g->nloops--;
            emit_line(g, "}");
            g->ind--;
            emit_line(g, "}");
            break;
        }
        default:
            compile_error(n->line, "unsupported statement");
    }
}

/* One method: static V m_Class_name(V self, int argc, V *argv) */
static void c_string_literal(Buf *b, const char *s, size_t n);
/* typed parameters: number, string, array, delegate, object, or a class name (an instance of that class or of a subclass).
   0 and null are accepted for every type but number (null is the number 0 in conceptc). */
enum { PT_NUM = 0, PT_STR, PT_ARR, PT_DEL, PT_OBJ, PT_CLS };
/* ---- typed parameters and call argument checks ---- */
/* PT_* kind of a parameter type name (number, string, array, delegate, object, or PT_CLS for a class name). */
static int param_type_kind(const char *t) {
    if (!strcmp(t, "number"))
        return PT_NUM;
    if (!strcmp(t, "string"))
        return PT_STR;
    if (!strcmp(t, "array"))
        return PT_ARR;
    if (!strcmp(t, "delegate"))
        return PT_DEL;
    if (!strcmp(t, "object"))
        return PT_OBJ;
    return PT_CLS;
}
/* Name of a PT_* kind, for messages. */
static const char *param_type_name(int k) {
    static const char *n[] = {"number", "string", "array", "delegate", "object"};
    return k < PT_CLS ? n[k] : "object";
}
/* A parameter type must be a known type name or class. */
static void check_param_type(Class *c, Method *m, Param *p) {
    if (!p->type)
        return;
    if (param_type_kind(p->type) == PT_CLS && !find_class(p->type) && !g_nmods)
        compile_error(p->tline, "parameter '%s' of %s.%s: unknown type '%s' (expected number, string, array, delegate, object or a class name)",
            p->name, c->name, m->name, p->type);
}
/* the type of an expression when it is obvious at compile time: a PT_* kind (class name in *cn for objects), -1 when it is not known or may be anything */
static int static_type_of(Node *n, const char **cn) {
    *cn = 0;
    if (!n)
        return -1;
    switch (n->k) {
        case N_NUM:
            return PT_NUM;
        case N_STR:
            return PT_STR;
        case N_ARR:
            return PT_ARR;
        case N_FUNC:
            return PT_DEL;
        case N_NEW:
            *cn = n->s;
            return PT_OBJ;
        case N_ASG:
        case N_COMMA:
            return -1;
    }
    return -1;
}
/* arguments that cannot be right are errors at compile time; the rest is checked when the call runs */
static void check_call_args(Class *c, Method *m, Node **args, int na, int line) {
    int i;
    (void)c;
    for (i = 0; i < na && i < m->np; i++) {
        Param *p = &m->params[i];
        int want, got;
        const char *cn, *wn;
        if (!p->type)
            continue;
        want = param_type_kind(p->type);
        got = static_type_of(args[i], &cn);
        if (got < 0)
            continue;
        wn = want == PT_CLS ? p->type : param_type_name(want);
        if (want == PT_CLS || want == PT_OBJ) {
            if (got == PT_OBJ && cn && want == PT_CLS) {
                Class *a = find_class(p->type), *d = find_class(cn);
                if (a && d && !isancestor(a, d))
                    compile_error(line, "argument %d of %s: class %s is given, but %s is expected", i + 1, m->name, cn, wn);
            } else if (got != PT_OBJ)
                compile_error(line, "argument %d of %s: %s is given, but %s is expected", i + 1, m->name, param_type_name(got), wn);
        } else if (got != want)
            compile_error(line, "argument %d of %s: %s is given, but %s is expected", i + 1, m->name, param_type_name(got), wn);
    }
}
/* ---- --max-func-size: a method whose C is too big for the C compiler is cut in several functions.
   The locals of the method move to a struct (F->l_name), the statements of the top level that do not return are packed in functions
   m_<class>_<method>__p<k>(self, argc, argv, F) of about --max-func-size bytes, and the method calls them one after the other. */
static int ol_scan_return(const char *t, size_t n) { /* 1 when the code has a return statement */
    size_t i = 0;
    while (i < n) {
        char c = t[i];
        if (c == '"' || c == '\'') {
            i++;
            while (i < n && t[i] != c) {
                if (t[i] == '\\')
                    i++;
                i++;
            }
            i++;
            continue;
        }
        if (c == '/' && i + 1 < n && t[i + 1] == '*') {
            i += 2;
            while (i + 1 < n && !(t[i] == '*' && t[i + 1] == '/'))
                i++;
            i += 2;
            continue;
        }
        if (c >= '0' && c <= '9') {
            while (i < n && (isalnum((unsigned char)t[i]) || t[i] == '_' || t[i] == '.'))
                i++;
            continue;
        }
        if (isalpha((unsigned char)c) || c == '_') {
            size_t st = i;
            while (i < n && (isalnum((unsigned char)t[i]) || t[i] == '_'))
                i++;
            if (i - st == 6 && !memcmp(t + st, "return", 6))
                return 1;
            continue;
        }
        i++;
    }
    return 0;
}
static void ol_rewrite(Buf *o, const char *t, size_t n, StrMap *names) { /* l_x and n_x of the locals become F->l_x and F->n_x */
    size_t i = 0, st = 0;
    while (i < n) {
        char c = t[i];
        if (c == '"' || c == '\'') {
            i++;
            while (i < n && t[i] != c) {
                if (t[i] == '\\')
                    i++;
                i++;
            }
            i++;
            continue;
        }
        if (c == '/' && i + 1 < n && t[i + 1] == '*') {
            i += 2;
            while (i + 1 < n && !(t[i] == '*' && t[i + 1] == '/'))
                i++;
            i += 2;
            continue;
        }
        if (c >= '0' && c <= '9') {
            while (i < n && (isalnum((unsigned char)t[i]) || t[i] == '_' || t[i] == '.'))
                i++;
            continue;
        }
        if (isalpha((unsigned char)c) || c == '_') {
            size_t s0 = i;
            while (i < n && (isalnum((unsigned char)t[i]) || t[i] == '_'))
                i++;
            if ((t[s0] == 'l' || t[s0] == 'n') && i - s0 > 2 && t[s0 + 1] == '_') {
                char sb[256], *key = i - s0 < sizeof sb ? sb : (char *)xmalloc(i - s0 + 1);
                memcpy(key, t + s0, i - s0);
                key[i - s0] = 0;
                if (strmap_get(names, key) >= 0) {
                    buf_put(o, t + st, s0 - st);
                    buf_put(o, "F->", 3);
                    st = s0;
                }
                if (key != sb)
                    free(key);
            }
            continue;
        }
        i++;
    }
    if (n > st)
        buf_put(o, t + st, n - st);
}
/* Cuts a method whose C is larger than --max-func-size into several functions (see the description above).
   The cut points are the @@ marker comments that gen_stmt leaves between top-level statements; every piece
   becomes m_<class>_<method>__p<k> and the original body just calls them in order. */
static int outline_method(Buf *out, MethodGen *g, Class *c, Method *m) {
    int ns = g->ncut, i, j, k, np = 0, ncall = 0;
    size_t T = g_maxfn, minc = g_ol_force ? 0 : T / 8;
    const char *b = g->body.p;
    size_t *st = (size_t *)xmalloc((ns + 1) * sizeof(size_t));
    char *ok = (char *)xmalloc(ns), *chunkof = (char *)xmalloc(ns);
    int *pend = (int *)xmalloc((ns + 1) * sizeof(int)), *pbeg = (int *)xmalloc((ns + 1) * sizeof(int));
    Buf sb = {0, 0, 0}, mb = {0, 0, 0};
    StrMap names;
    const char *stc = g_maxc ? "" : "static ";
    memset(&names, 0, sizeof names);
    st[0] = g->s0;
    for (i = 0; i < ns; i++)
        st[i + 1] = g->cut[i];
    for (i = 0; i < ns; i++) {
        ok[i] = !ol_scan_return(b + st[i], st[i + 1] - st[i]);
        chunkof[i] = 0;
    }
    for (i = 0; i < ns;) { /* runs of statements that can move, cut in pieces of about T bytes */
        size_t sz = 0;
        j = i;
        if (!ok[i]) {
            i++;
            continue;
        }
        while (j < ns && ok[j] && (sz == 0 || sz + (st[j + 1] - st[j]) <= T)) {
            sz += st[j + 1] - st[j];
            j++;
        }
        if (sz > minc || g_ol_force) {
            pbeg[np] = i;
            pend[np] = j;
            np++;
            for (k = i; k < j; k++)
                chunkof[k] = 1;
        }
        i = j;
    }
    if (np == 0) {
        free(st);
        free(ok);
        free(chunkof);
        free(pend);
        free(pbeg);
        return 0;
    }
    /* the struct with the locals */
    buf_printf(&sb, "#ifndef FRS_%s_%s\n#define FRS_%s_%s\nstruct Fr_%s_%s {\n", c->name, m->name, c->name, m->name, c->name, m->name);
    for (i = 0; i < g->nloc; i++) {
        char *key = format_alloc("%c_%s", g->lt && g->lt[i] ? 'n' : 'l', g->loc[i]);
        strmap_put(&names, key, 1);
        if (g->lt && g->lt[i])
            buf_printf(&sb, "    %s n_%s;\n", g->lt[i] == 'I' ? "long long" : "double", g->loc[i]);
        else
            buf_printf(&sb, "    V l_%s;\n", g->loc[i]);
    }
    if (!g->nloc)
        buf_puts(&sb, "    int unused_;\n");
    buf_puts(&sb, "};\n#endif\n");
    /* the functions */
    for (k = 0; k < np; k++) {
        Buf cb = {0, 0, 0};
        buf_puts(out, sb.p);
        buf_printf(out, "%svoid m_%s_%s__p%d(V self, int argc, V *argv, void *Fv) {\n    struct Fr_%s_%s *F = (struct Fr_%s_%s *)Fv;\n", stc,
             c->name, m->name, k, c->name, m->name, c->name, m->name);
        if (g->maxt) {
            buf_puts(out, "    V ");
            for (i = 1; i <= g->maxt; i++)
                buf_printf(out, "%st%d = mk(0.0)", i > 1 ? ", " : "", i);
            buf_puts(out, ";\n");
        }
        if (g_trace)
            buf_puts(out, "    FRDECL;\n");
        buf_puts(out, "    (void)self; (void)argc; (void)argv; (void)F;\n");
        ol_rewrite(&cb, b + st[pbeg[k]], st[pend[k]] - st[pbeg[k]], &names);
        buf_put(out, cb.p ? cb.p : "", cb.n);
        free(cb.p);
        buf_puts(out, "}\n\n/*@@*/\n");
    }
    /* the method */
    buf_puts(out, sb.p);
    buf_printf(out, "%sV m_%s_%s(V self, int argc, V *argv) {\n    struct Fr_%s_%s Fs; struct Fr_%s_%s *F = &Fs;\n", stc, c->name, m->name,
         c->name, m->name, c->name, m->name);
    for (i = 0; i < g->nloc; i++) {
        int pidx = -1;
        for (j = 0; j < m->np; j++)
            if (!strcmp(m->params[j].name, g->loc[i]))
                pidx = j;
        if (pidx >= 0)
            buf_printf(out, "    F->l_%s = argc > %d ? argv[%d] : mk(0.0);\n", g->loc[i], pidx, pidx);
        else if (g->lt && g->lt[i])
            buf_printf(out, "    F->n_%s = 0;\n", g->loc[i]);
        else
            buf_printf(out, "    F->l_%s = mk(0.0);\n", g->loc[i]);
    }
    if (g->maxt) {
        buf_puts(out, "    V ");
        for (i = 1; i <= g->maxt; i++)
            buf_printf(out, "%st%d = mk(0.0)", i > 1 ? ", " : "", i);
        buf_puts(out, ";\n");
    }
    buf_printf(out, "    { int i_; for (i_ = %d; i_ < argc; i_++) dec(argv[i_]); }\n    (void)self;\n", m->np);
    if (g_trace) {
        Buf fb = {0, 0, 0};
        c_string_literal(&fb, c->file, strlen(c->file));
        buf_printf(out, "    FENTER(\"%s.%s\", %s, %d);\n    FRDECL;\n", c->name, m->name, fb.p, m->line);
        free(fb.p);
    }
    ol_rewrite(out, b, g->s0, &names);
    for (i = 0, k = 0; i < ns;) {
        if (chunkof[i]) {
            buf_printf(out, "        m_%s_%s__p%d(self, argc, argv, F);\n", c->name, m->name, k);
            i = pend[k];
            k++;
            ncall++;
        } else {
            size_t e = st[i + 1];
            j = i + 1;
            while (j < ns && !chunkof[j]) {
                e = st[j + 1];
                j++;
            }
            ol_rewrite(out, b + st[i], e - st[i], &names);
            i = j;
        }
    }
    ol_rewrite(out, b + st[ns], g->body.n - st[ns], &names);
    buf_puts(out, "}\n\n");
    free(g->body.p);
    g->body.p = 0;
    free(sb.p);
    free(mb.p);
    free(st);
    free(ok);
    free(chunkof);
    free(pend);
    free(pbeg);
    (void)ncall;
    return 1;
}
/* Generates the C function of one method: parameters (defaults, type checks), locals, the body, the cleanup,
   and for async methods the coroutine form. pre_inits are the member initializers (constructors only). */
static void gen_method(Buf *out, Class *c, Method *m, Node *pre_inits) {
    MethodGen g;
    int i;
    Node *body = m->body;
    memset(&g, 0, sizeof g);
    g.cls = c;
    g.meth = m;
    for (i = 0; i < m->np; i++) {
        if (m->params[i].ref && i > 30)
            compile_error(m->line, "too many parameters");
        if (is_local(&g, m->params[i].name))
            compile_error(m->line, "duplicate parameter %s", m->params[i].name);
        add_local(&g, m->params[i].name);
    }
    collect_locals(&g, body);
    collect_locals(&g, pre_inits);
    infer_types(&g, body, pre_inits);
    if (!strcmp(m->name, "__op_IDX")) /* obj[i] = v: the runtime asks operator [] where its result lives (see rt_ref_mem/rt_ref_idx) */
        emit_line(&g, "int want_ref_ = g_want_ref; g_want_ref = 0;");
    for (i = 0; i < m->np; i++) {
        emit_line(&g, "if (argc <= %d) {", i);
        g.ind++;
        check_param_type(c, m, &m->params[i]);
        if (m->params[i].def && m->params[i].type) {
            const char *cn;
            int got = static_type_of(m->params[i].def, &cn), want = param_type_kind(m->params[i].type); /* the default value must have the type */
            if (got >= 0 && ((want < PT_OBJ && got != want) || (want >= PT_OBJ && got != PT_OBJ)))
                compile_error(m->params[i].tline, "default value of parameter '%s' of %s.%s is %s, but %s is expected", m->params[i].name, c->name,
                    m->name, param_type_name(got), m->params[i].type);
        }
        if (m->params[i].def) {
            CExpr r = gen_expr(&g, m->params[i].def, 1);
            emit_line(&g, "l_%s = %s;", m->params[i].name, make_owned(&g, r));
        }
        g.nt = 0;
        g.ind--;
        emit_line(&g, "}");
    }
    {
        int ntyped = 0;
        for (i = 0; i < m->np; i++)
            if (m->params[i].type) { /* the types of the arguments that were given: every wrong one is reported */
                if (!ntyped++)
                    emit_line(&g, "int pbad_ = 0;");
                emit_line(&g, "if (argc > %d && !rt_chkp(l_%s, %d, \"%s\", \"%s.%s\", %d, \"%s\")) pbad_ = 1;", i, m->params[i].name,
                    param_type_kind(m->params[i].type), m->params[i].type, c->name, m->name, i + 1, m->params[i].name);
            }
        if (ntyped) { /* a wrong argument: the function is not run, it gives 0 (the error was printed) */
            emit_line(&g, "if (pbad_) {");
            g.ind++;
            emit_method_cleanup(&g);
            emit_line(&g, "return mk(0.0);");
            g.ind--;
            emit_line(&g, "}");
        }
    }
    if (pre_inits)
        gen_stmt(&g, pre_inits);
    if (g_maxfn && body &&
        body->k == S_BLOCK) { /* the same code as stmt() makes for a block, but the end of every statement is remembered */
        g.nt = 0;
        emit_line(&g, "{");
        g.ind++;
        g.s0 = g.body.n;
        for (i = 0; i < body->nl; i++) {
            gen_stmt(&g, body->list[i]);
            if (g.ncut == g.ccut) {
                g.ccut = g.ccut ? g.ccut * 2 : 256;
                g.cut = (size_t *)realloc(g.cut, g.ccut * sizeof(size_t));
            }
            g.cut[g.ncut++] = g.body.n;
        }
        g.ind--;
        emit_line(&g, "}");
    } else
        gen_stmt(&g, body);
    emit_method_cleanup(&g);
    emit_line(&g, "return mk(0.0);");
    if (g_maxfn && g.ncut > 0 && !g.hastry && !g.hasawait && strcmp(m->name, "__op_IDX") && (g_ol_force || g.body.n > g_maxfn) &&
        outline_method(out, &g, c, m)) {
        free(g.cut);
        return;
    }
    free(g.cut);
    g.cut = 0;
    if (g.hasawait)
        buf_puts(out, "#undef FLN\n#define FLN(l) FLNS(l)\n");
    if (g.hasawait)
        buf_printf(out, "static V m_%s_%s__co(V self, int argc, V *argv) {\n", c->name, m->name);
    else
        buf_printf(out, "%sV m_%s_%s(V self, int argc, V *argv) {\n", g_maxc ? "" : "static ", c->name, m->name);
    for (i = 0; i < g.nloc; i++) {
        int pidx = -1, j;
        for (j = 0; j < m->np; j++)
            if (!strcmp(m->params[j].name, g.loc[i]))
                pidx = j;
        if (pidx >= 0)
            buf_printf(out, "    V l_%s = argc > %d ? argv[%d] : mk(0.0);\n", g.loc[i], pidx, pidx);
        else if (g.lt[i]) {
            buf_printf(out, "    %s n_%s = 0;\n", g.lt[i] == 'I' ? "long long" : "double", g.loc[i]);
            continue;
        } else
            buf_printf(out, "    V l_%s = mk(0.0);\n", g.loc[i]);
        if (g.hastry)
            buf_printf(out, "    rt_pin(&l_%s);\n", g.loc[i]);
    }
    if (g.maxt) {
        buf_puts(out, "    V ");
        for (i = 1; i <= g.maxt; i++)
            buf_printf(out, "%st%d = mk(0.0)", i > 1 ? ", " : "", i);
        buf_puts(out, ";\n");
    }
    buf_printf(out, "    { int i_; for (i_ = %d; i_ < argc; i_++) dec(argv[i_]); }\n    (void)self;\n", m->np);
    if (g_trace) {
        Buf fb = {0, 0, 0};
        c_string_literal(&fb, c->file, strlen(c->file));
        buf_printf(out, "    FENTER(\"%s.%s\", %s, %d);\n", c->name, m->name, fb.p, m->line);
        if (!g.hasawait)
            buf_puts(out, "    FRDECL;\n");
    }
    buf_puts(out, g.body.p ? g.body.p : "");
    free(g.body.p);
    g.body.p = 0;
    buf_puts(out, "}\n\n");
    if (g.hasawait)
        buf_puts(out, "#undef FLN\n#define FLN(l) (fr_->line = (l))\n");
    if (g.hasawait)
        buf_printf(out, "%sV m_%s_%s(V self, int argc, V *argv) { return co_run(m_%s_%s__co, self, argc, argv); }\n\n", g_maxc ? "" : "static ",
             c->name, m->name, c->name, m->name);
}

/* Writes n bytes as a C string literal (with escapes). */
static void c_string_literal(Buf *b, const char *s, size_t n) {
    size_t i;
    buf_puts(b, "\"");
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c >= 32 && c < 127 && c != '"' && c != '\\' && c != '?')
            buf_put(b, (const char *)&c, 1);
        else
            buf_printf(b, "\\%03o", c);
    }
    buf_puts(b, "\"");
}

/* the interpreter's built-in classes and constants are written in Concept (conceptc_builtin.con);
   they are parsed together with the program, but only the ones that the program mentions */
static int word_in_text(const char *src, const char *w) {
    size_t n = strlen(w);
    const char *p = src;
    while ((p = strstr(p, w)) != 0) {
        int a = p == src || !is_ident_char((unsigned char)p[-1]), b = !is_ident_char((unsigned char)p[n]);
        if (a && b)
            return 1;
        p += n;
    }
    return 0;
}
/* Is the word w used in the program or in any included file? (decides which built-in classes are loaded) */
static int source_mentions(const char *src, const char *w) {
    return word_in_text(src, w) || (g_inctext.p && word_in_text(g_inctext.p, w));
}
/* the built-in constants (M_PI, LOG_WARN, ...) are macros defined before the program is read; a define of the program itself wins */
static void load_builtin_constants(Toks *prog) {
    Buf sec = {0, 0, 0};
    int i, in = 0;
    const char *saved = g_file;
    for (i = 0; BUILTIN_LINES[i]; i++) {
        const char *ln = BUILTIN_LINES[i];
        if (!strncmp(ln, "//@@ ", 5)) {
            if (in)
                break;
            in = !strncmp(ln + 5, "consts", 6);
            continue;
        }
        if (in)
            buf_puts(&sec, ln);
    }
    if (sec.p) {
        Toks T;
        Parser P;
        int k, j;
        memset(&T, 0, sizeof T);
        tokenize(&T, sec.p, 1);
        P.T = &T;
        g_file = "<builtin>";
        g_inbuiltin = 1;
        parse_program(&P);
        g_inbuiltin = 0;
        g_file = saved;
        for (k = 0; k < prog->n; k++)
            if (k && prog->t[k - 1].k == K_ID && prog->t[k - 1].s && !strcmp(prog->t[k - 1].s, "define") && prog->t[k].s)
                for (j = 0; j < g_nmac; j++)
                    if (!strcmp(g_mac[j].name, prog->t[k].s)) {
                        g_mac[j] = g_mac[--g_nmac];
                        g_mhvalid = 0;
                        break;
                    }
        expand_macros(prog, 0, g_mac, g_nmac, 0, 0);
    }
}
/* Parses the built-in classes (conceptc_builtin.con, sections starting with '//@@ Name') that the program uses. */
static void load_builtin_classes(const char *src) {
    Buf sec = {0, 0, 0};
    char name[64] = "";
    int i;
    const char *saved = g_file;
    for (i = 0;; i++) {
        const char *ln = BUILTIN_LINES[i];
        int end = ln == 0, hdr = ln && !strncmp(ln, "//@@ ", 5);
        if (end || hdr) {
            if (name[0] && sec.p && strcmp(name, "consts") && !find_class(name) &&
                (source_mentions(src, name) || (g_regex_lit && !strcmp(name, "RegExp")))) {
                Toks T;
                Parser P;
                memset(&T, 0, sizeof T);
                tokenize(&T, sec.p, 1);
                P.T = &T;
                expand_macros(&T, 0, g_mac, g_nmac, 0, 0);
                g_file = "<builtin>";
                g_inbuiltin = 1;
                parse_program(&P);
                g_inbuiltin = 0;
                g_file = saved;
            }
            sec.n = 0;
            if (sec.p)
                sec.p[0] = 0;
            if (end)
                break;
            {
                const char *q = ln + 5;
                size_t k = 0;
                while (q[k] && q[k] != '\n' && k < sizeof name - 1) {
                    name[k] = q[k];
                    k++;
                }
                name[k] = 0;
            }
            continue;
        }
        buf_puts(&sec, ln);
    }
    (void)sec;
}
/* class inheritance: every class gets the members of its parents (in the order of the extends list), then its own;
   an own member replaces an inherited one of the same name, and the parent's version stays reachable as Parent::name() */
static void mark_overridden(const char *n) {
    if (is_overridden_name(n))
        return;
    g_virt = (char **)realloc(g_virt, (g_nvirt + 1) * sizeof(char *));
    g_virt[g_nvirt] = arena_strdup(n);
    strmap_put(&g_virtset, g_virt[g_nvirt], 1);
    g_nvirt++;
}
/* Does class c declare its own member called n (so the inherited one must not be copied)? */
static int class_overrides(Class *c, const char *n) {
    int i;
    for (i = 0; i < c->novr; i++)
        if (!strcmp(c->ovr[i], n))
            return 1;
    return 0;
}
/* ------------------------------------------------------------ compile-time warnings
   10001 possibly incorrect assignment (if (a=1))     10002 empty statement as a loop/if body
   10003 variable declared but never used             10008 useless expression
   10010 variable assigned but its value never used   10011 unreachable code
   10012 self assignment                              10013 division by a constant zero
   10014 local hides a class member                   10015 not all code paths return a value
   (10004/10009 constant redefinition, 10005/10006 pragma are emitted by the parser) */
typedef struct {
    char *name;
    int line, kind, nuse, nasg;
} WarnLocal; /* kind: 0 var, 1 parameter, 2 catch variable */
typedef struct {
    WarnLocal *l;
    int n;
    Class *c;
    Method *m;
    const char *file;
} WarnCtx;
/* Warnings: the local named s, or NULL. */
static WarnLocal *warn_find_local(WarnCtx *w, const char *s) {
    int i;
    for (i = 0; i < w->n; i++)
        if (!strcmp(w->l[i].name, s))
            return &w->l[i];
    return 0;
}
/* Warnings: records a local (var, parameter or catch variable), once. */
static WarnLocal *warn_declare_local(WarnCtx *w, const char *s, int line, int kind) {
    WarnLocal *x = warn_find_local(w, s);
    if (x)
        return x;
    w->l = (WarnLocal *)realloc(w->l, (w->n + 1) * sizeof(WarnLocal));
    x = &w->l[w->n++];
    memset(x, 0, sizeof *x);
    x->name = (char *)s;
    x->line = line;
    x->kind = kind;
    if (kind == 0 && g_wextra) {
        int i;
        for (i = 0; i < w->c->nf; i++)
            if (!strcmp(w->c->f[i].name, s)) {
                report_warning(w->file, line, 10014, "Variable '%s' hides a member of class %s (in %s.%s)", s, w->c->name, w->c->name, w->m->name);
                break;
            }
    }
    return x;
}
/* Is n return, throw, break or continue (code after it is unreachable)? */
static int warn_is_terminator(Node *n) {
    return n && (n->k == S_RET || n->k == S_THROW || n->k == S_BRK || n->k == S_CONT);
}
/* Warnings for a condition: 10001 '=' used instead of '=='. */
static void warn_check_condition(WarnCtx *w, Node *e) {
    if (!e)
        return;
    if (e->k == N_ASG && e->s && (!strcmp(e->s, "=") || !strcmp(e->s, "=&")) && e->n != 1)
        report_warning(w->file, e->line, 10001,
              "Possibly incorrect assignment: do you mean '==' instead of '=' ? (in %s.%s; use (a = b) if it is intended)", w->c->name,
              w->m->name);
    else if (e->k == N_BIN && e->s && (!strcmp(e->s, "&&") || !strcmp(e->s, "||"))) {
        warn_check_condition(w, e->a);
        warn_check_condition(w, e->b);
    } else if (e->k == N_UN && e->s && !strcmp(e->s, "!"))
        warn_check_condition(w, e->a);
}
/* Warnings for the body of if/while/for: 10002 an empty statement as the body. */
static void warn_check_body(WarnCtx *w, Node *b) {
    if (b && b->k == S_BLOCK && b->nl == 0 && b->n == 1)
        report_warning(w->file, b->line, 10002, "Empty statement encountered. Is this your intention ? (in %s.%s)", w->c->name, w->m->name);
}
static int warn_is_const_zero(Node *n) {
    return n && n->k == N_NUM && n->n == 0;
}
/* Walks a statement/expression tree and produces the warnings (unused variables, useless expressions,
   unreachable code, self assignment, division by zero ...). Counts uses and assignments of each local. */
static void warn_walk(WarnCtx *w, Node *n) {
    int i;
    if (!n)
        return;
    switch (n->k) {
        case S_VAR:
            for (i = 0; i < n->nl; i++) {
                Node *it = n->list[i];
                WarnLocal *x = warn_declare_local(w, it->s, it->line, 0);
                if (it->a) {
                    x->nasg++;
                    warn_walk(w, it->a);
                }
            }
            return;
        case N_ID:
            if (n->n == 1) {
                WarnLocal *x = warn_declare_local(w, n->s, n->line, 0);
                x->nuse++; /* var inside an expression: passed as an output argument */
            } else {
                WarnLocal *x = warn_find_local(w, n->s);
                if (x)
                    x->nuse++;
            }
            return;
        case N_ASG:
            if (n->s && (!strcmp(n->s, "=") || !strcmp(n->s, "=&")) && n->a && n->a->k == N_ID) {
                WarnLocal *x = n->a->n == 1 ? warn_declare_local(w, n->a->s, n->a->line, 0) : warn_find_local(w, n->a->s);
                if (n->b && n->b->k == N_ID && n->b->n == 0 && !strcmp(n->a->s, n->b->s) && !strcmp(n->s, "="))
                    report_warning(w->file, n->line, 10012, "Variable '%s' is assigned to itself (in %s.%s)", n->a->s, w->c->name, w->m->name);
                if (x)
                    x->nasg++;
                warn_walk(w, n->b);
                return;
            }
            if (n->s && (!strcmp(n->s, "/=") || !strcmp(n->s, "%=")) && warn_is_const_zero(n->b))
                report_warning(w->file, n->line, 10013, "Division by zero (in %s.%s)", w->c->name, w->m->name);
            break;
        case N_CALL:
        case N_NEW: /* an assignment/declaration passed as an argument is an output argument (by reference) */
            warn_walk(w, n->a);
            for (i = 0; i < n->nl; i++) {
                Node *g = n->list[i];
                if (g && g->k == N_ASG && g->a && g->a->k == N_ID) {
                    WarnLocal *x = g->a->n == 1 ? warn_declare_local(w, g->a->s, g->a->line, 0) : warn_find_local(w, g->a->s);
                    if (x) {
                        x->nuse++;
                        x->nasg++;
                    }
                    warn_walk(w, g->b);
                } else
                    warn_walk(w, g);
            }
            return;
        case N_BIN:
            if (n->s && (!strcmp(n->s, "/") || !strcmp(n->s, "%")) && warn_is_const_zero(n->b))
                report_warning(w->file, n->line, 10013, "Division by zero (in %s.%s)", w->c->name, w->m->name);
            break;
        case S_TRY: {
            WarnLocal *x = warn_declare_local(w, n->s, n->line, 2);
            x->nuse++;
            x->nasg++;
            break;
        }
        case S_IF:
            warn_check_condition(w, n->a);
            warn_check_body(w, n->b);
            warn_check_body(w, NC(n));
            break;
        case S_WHILE:
            warn_check_condition(w, n->a);
            warn_check_body(w, n->b);
            break;
        case S_DO:
            warn_check_condition(w, n->b);
            break;
        case S_FOR:
            warn_check_condition(w, n->b);
            warn_check_body(w, ND(n));
            break;
        case S_EXPR: {
            Node *e = n->a;
            if (e && (e->k == N_NUM || (e->k == N_STR && 0) || (e->k == N_ID && e->n == 0) || e->k == N_BIN ||
                      (e->k == N_UN && e->s && (!strcmp(e->s, "!") || !strcmp(e->s, "-") || !strcmp(e->s, "+") || !strcmp(e->s, "~")))))
                report_warning(w->file, e->line, 10008, "Useless expression, unless using an overloaded operator (in %s.%s)", w->c->name,
                      w->m->name);
            break;
        }
        case S_BLOCK:
            for (i = 1; i < n->nl; i++)
                if (warn_is_terminator(n->list[i - 1]) && !(n->list[i]->k == S_BLOCK && n->list[i]->nl == 0) && n->list[i]->k != S_BRK) {
                    report_warning(w->file, n->list[i]->line, 10011, "Unreachable code (in %s.%s)", w->c->name, w->m->name);
                    break;
                }
            break;
    }
    warn_walk(w, n->a);
    warn_walk(w, n->b);
    warn_walk(w, NC(n));
    warn_walk(w, ND(n));
    for (i = 0; i < n->nl; i++)
        warn_walk(w, n->list[i]);
}
/* Does the body contain 'return value;'? */
static int warn_has_return(Node *n) {
    int i;
    if (!n)
        return 0;
    if (n->k == S_RET && n->a)
        return 1;
    if (warn_has_return(n->a) || warn_has_return(n->b) || warn_has_return(NC(n)) || warn_has_return(ND(n)))
        return 1;
    for (i = 0; i < n->nl; i++)
        if (warn_has_return(n->list[i]))
            return 1;
    return 0;
}
static int warn_always_leaves(Node *n) { /* does the statement always leave the function (return/throw), as far as can be told */
    int i;
    if (!n)
        return 0;
    switch (n->k) {
        case S_RET:
        case S_THROW:
            return 1;
        case S_BLOCK:
            for (i = 0; i < n->nl; i++)
                if (warn_always_leaves(n->list[i]))
                    return 1;
            return 0;
        case S_IF:
            return NC(n) && warn_always_leaves(n->b) && warn_always_leaves(NC(n));
        case S_TRY:
            return warn_always_leaves(n->a) && warn_always_leaves(n->b);
        case S_WHILE:
            return n->a && n->a->k == N_NUM && n->a->n != 0;
        case S_FOR:
            return !n->b || (n->b->k == N_NUM && n->b->n != 0);
        case S_DO:
            return (n->b && n->b->k == N_NUM && n->b->n != 0) || warn_always_leaves(n->a);
        case S_SWITCH:
            return 1; /* not analyzed */
    }
    return 0;
}
/* Runs the warning checks over every method of every class (only when warnings are on). */
static void run_warnings(void) {
    int ci, mi, i;
    if (!g_warn_on)
        return;
    for (ci = 0; ci < g_ncls; ci++) {
        Class *c = &g_cls[ci];
        if (c->bi)
            continue;
        for (mi = 0; mi < c->nm; mi++) {
            Method *m = &c->m[mi];
            WarnCtx w;
            const char *file = c->file ? c->file : g_file;
            if (m->impl || !m->body)
                continue;
            g_wq_on = 1;
            memset(&w, 0, sizeof w);
            w.c = c;
            w.m = m;
            w.file = file;
            for (i = 0; i < m->np; i++)
                warn_declare_local(&w, m->params[i].name, m->line, 1);
            warn_walk(&w, m->body);
            for (i = 0; i < w.n; i++) {
                WarnLocal *x = &w.l[i];
                if (x->kind != 0)
                    continue;
                if (!x->nuse && !x->nasg)
                    report_warning(file, x->line, 10003, "Variable '%s' is declared, but never used (in %s.%s)", x->name, c->name, m->name);
                else if (!x->nuse)
                    report_warning(file, x->line, 10010, "Variable '%s' is assigned, but its value is never used (in %s.%s)", x->name, c->name,
                          m->name);
            }
            if (g_wextra && strcmp(m->name, c->name) && strcmp(m->name, "finalize") && warn_has_return(m->body) && !warn_always_leaves(m->body))
                report_warning(file, m->line, 10015, "Not all code paths of %s.%s return a value", c->name, m->name);
            g_wq_on = 0;
            flush_queued_warnings();
            free(w.l);
        }
    }
}
/* ---- class inheritance and flattening ---- */
/* Class inheritance: every class gets the members (fields, methods, properties) of its parents, in the order of
   the extends list, then its own. Also gives every class a constructor, and notes which methods are overridden. */
static void resolve_inheritance(void) {
    g_anyok = 0;
    int ci, i, j, k;
    const char *saved_file = g_file;
    for (ci = 0; ci < g_ncls; ci++) {
        Class *c = &g_cls[ci];
        Field *nf = 0;
        g_file = c->file; /* errors are reported with the file of the class */
        Method *nm = 0;
        Prop *np = 0;
        int nnf = 0, nnm = 0, nnp = 0;
        if (c->ctor < 0) { /* every class has a constructor (empty when not written), so that super() always works */
            Method m;
            memset(&m, 0, sizeof m);
            m.name = c->name;
            m.body = new_node(S_BLOCK, c->line);
            m.line = c->line;
            c->m = (Method *)realloc(c->m, (c->nm + 1) * sizeof(Method));
            c->m[c->nm++] = m;
            c->ctor = c->nm - 1;
        }
        for (i = 0; i < c->npar; i++) {
            Class *p = find_class(c->par[i]);
            if (!p)
                compile_error(c->line, "class %s extends %s, which is not defined", c->name, c->par[i]);
            if (p >= c)
                compile_error(c->line, "class %s must be defined before the class %s that extends it", p->name, c->name);
            for (j = 0; j < p->nf; j++) {
                if (class_overrides(c, p->f[j].name))
                    continue;
                for (k = 0; k < nnf; k++)
                    if (!strcmp(nf[k].name, p->f[j].name))
                        break;
                if (k == nnf) {
                    nf = (Field *)realloc(nf, (nnf + 1) * sizeof(Field));
                    nf[nnf++] = p->f[j];
                }
            }
            for (j = 0; j < p->nm; j++) {
                Method *pm = &p->m[j];
                const char *pi = method_impl_class(p, pm);
                if (class_overrides(c, pm->name) && strcmp(pm->name, p->name))
                    continue;
                for (k = 0; k < nnm; k++)
                    if (!strcmp(nm[k].name, pm->name))
                        break;
                if (k < nnm) {
                    if (strcmp(method_impl_class(c, &nm[k]), pi))
                        nm[k].st |= 2; /* a conflict, an error unless the class defines the member itself */
                    continue;
                }
                nm = (Method *)realloc(nm, (nnm + 1) * sizeof(Method));
                nm[nnm] = *pm;
                nm[nnm].impl = arena_strdup(pi);
                nnm++;
            }
            for (j = 0; j < p->npr; j++) {
                if (class_overrides(c, p->pr[j].name))
                    continue;
                for (k = 0; k < nnp; k++)
                    if (!strcmp(np[k].name, p->pr[j].name))
                        break;
                if (k == nnp) {
                    np = (Prop *)realloc(np, (nnp + 1) * sizeof(Prop));
                    np[nnp++] = p->pr[j];
                }
            }
        }
        for (j = 0; j < c->nf; j++) {
            for (k = 0; k < nnf; k++)
                if (!strcmp(nf[k].name, c->f[j].name))
                    break;
            if (k < nnf)
                nf[k] = c->f[j];
            else {
                nf = (Field *)realloc(nf, (nnf + 1) * sizeof(Field));
                nf[nnf++] = c->f[j];
            }
        }
        for (j = 0; j < c->nm; j++) {
            for (k = 0; k < nnm; k++)
                if (!strcmp(nm[k].name, c->m[j].name))
                    break;
            if (k < nnm) {
                mark_overridden(c->m[j].name);
                nm[k] = c->m[j];
            } else {
                nm = (Method *)realloc(nm, (nnm + 1) * sizeof(Method));
                nm[nnm++] = c->m[j];
            }
        }
        for (j = 0; j < c->npr; j++) {
            for (k = 0; k < nnp; k++)
                if (!strcmp(np[k].name, c->pr[j].name))
                    break;
            if (k < nnp)
                np[k] = c->pr[j];
            else {
                np = (Prop *)realloc(np, (nnp + 1) * sizeof(Prop));
                np[nnp++] = c->pr[j];
            }
        }
        for (k = 0; k < nnm; k++)
            if (nm[k].st & 2)
                compile_error(c->line, "member %s of class %s is inherited from two different classes; define it in %s", nm[k].name, c->name,
                    c->name);
        if (c->npar) {
            c->f = nf;
            c->nf = nnf;
            c->m = nm;
            c->nm = nnm;
            c->pr = np;
            c->npr = nnp;
            for (j = 0; j < c->nm; j++)
                if (!c->m[j].impl && !strcmp(c->m[j].name, c->name))
                    c->ctor = j;
        }
    }
    g_file = saved_file;
}
/* The generated methods and declarations can be very large: past a threshold they are moved to a temporary file (when one can be made),
   so that the memory in use stays small. The output is the same. */
typedef struct {
    Buf b;
    FILE *tmp;
} Spill;
/* Moves the buffer to a temporary file when it passes 1 MB (keeps memory low for huge programs). */
static void spill_flush_if_big(Spill *s) {
    if (s->b.n < ((size_t)1 << 20))
        return;
    if (!s->tmp)
        s->tmp = tmpfile();
    if (!s->tmp)
        return;
    fwrite(s->b.p, 1, s->b.n, s->tmp);
    s->b.n = 0;
    s->b.p[0] = 0;
    if (s->b.cap > ((size_t)16 << 20)) {
        free(s->b.p);
        s->b.p = 0;
        s->b.cap = 0;
    }
}
/* Copies the temporary file and the rest of the buffer to f, then empties the spill. */
static void spill_write(Spill *s, FILE *f) {
    if (s->tmp) {
        char *buf = (char *)xmalloc(1 << 16);
        size_t k;
        fflush(s->tmp);
        rewind(s->tmp);
        while ((k = fread(buf, 1, 1 << 16, s->tmp)) > 0)
            fwrite(buf, 1, k, f);
        free(buf);
        fclose(s->tmp);
        s->tmp = 0;
    }
    if (s->b.p)
        fputs(s->b.p, f);
    free(s->b.p);
    s->b.p = 0;
    s->b.n = s->b.cap = 0;
}
/* ------------------------------------------------------------ --max-c-size: the program in several C files
   With --max-c-size N the generated C is not one file. The runtime goes to <out>.h and the code is cut in pieces (a method, the allocator of a
   class, the initializer of a class ...) that are packed in the files <out>.1.c, <out>.2.c ... of at most N bytes (a piece that is bigger than
   N gets a file of its own). What a piece uses from another file is declared at the top of its file, and only that, so a file does not grow with
   the size of the program: the functions m_<class>_<method>, new_<class>, alloc_<class>, init_cls_<n>, the variables ci_<class> and the
   string literals (each one is defined in the first file that uses it). The variables of the runtime are defined in the first file (CC_OWNER). */
typedef struct {
    char *base;       /* "<out>": the common start of the file names */
    char *hdr;        /* name of the header, without directory */
    int ntu;          /* number of C files written so far */
    char **files;     /* the C files that are written */
    Buf body;         /* the code of the file in progress */
    size_t pre;       /* size of the declarations that the file in progress needs (counts toward the limit) */
    StrMap ids;       /* the shared names that the file in progress already declares */
    int *ltu, *lseen; /* per literal: the file that defines it, and the file in which it was used last */
    int lcap;         /* capacity of ltu and lseen */
    int *lu;          /* the literals used by the file in progress (index)... */
    unsigned char *ld; /* ...and whether each one is defined here (1) or only declared (0) */
    int nlu, clu;     /* count and capacity of lu */
} PackState;
static PackState g_pack;
/* Classifies an identifier of generated code: 1 m_ (method), 2 new_, 3 alloc_, 4 ci_ (class info), 5 init_cls_,
   6 m_..__p<k> (a part of a cut method). These names are shared between the C files and need a declaration;
   0 is any other name. */
static int pack_name_kind(const char *t, size_t len) {
    if (len > 4 && !memcmp(t + len - 4, "__co", 4))
        return 0;                         /* the body of an async method: private to its file */
    if (len > 2 && !memcmp(t, "m_", 2)) { /* m_<class>_<method>__p<k>: a part of a big method */
        size_t q = len;
        while (q > 0 && t[q - 1] >= '0' && t[q - 1] <= '9')
            q--;
        return q < len && q >= 5 && !memcmp(t + q - 3, "__p", 3) ? 6 : 1;
    }
    if (len > 4 && !memcmp(t, "new_", 4))
        return 2;
    if (len > 6 && !memcmp(t, "alloc_", 6))
        return 3;
    if (len > 3 && !memcmp(t, "ci_", 3))
        return 4;
    if (len > 9 && !memcmp(t, "init_cls_", 9))
        return 5;
    return 0;
}
/* The prototype/extern line for a shared name (kind as in pack_name_kind). */
static void pack_declaration(Buf *b, const char *id, size_t n, int kind) {
    char *s = (char *)xmalloc(n + 1);
    memcpy(s, id, n);
    s[n] = 0;
    switch (kind) {
        case 1:
            buf_printf(b, "V %s(V self, int argc, V *argv);\n", s);
            break;
        case 2:
            buf_printf(b, "V %s(int argc, V *argv);\n", s);
            break;
        case 3:
            buf_printf(b, "V %s(void);\n", s);
            break;
        case 4:
            buf_printf(b, "extern Cls %s;\n", s);
            break;
        case 6:
            buf_printf(b, "void %s(V self, int argc, V *argv, void *Fv);\n", s);
            break;
        default:
            buf_printf(b, "void %s(void);\n", s);
            break;
    }
    free(s);
}
/* Upper bound of the size of the line that pack_declaration writes. */
static size_t pack_declaration_size(size_t n, int kind) {
    switch (kind) {
        case 1:
            return n + 33;
        case 2:
            return n + 28;
        case 3:
            return n + 15;
        case 4:
            return n + 15;
        case 6:
            return n + 50;
        default:
            return n + 14;
    }
}
static void pack_literal(Buf *b, int i, int def) { /* the definition (or the declaration) of a string literal */
    Buf cs = {0, 0, 0};
    if (!def) {
        buf_printf(b, "extern const struct { int rc; size_t len; char d[%lu]; } L%d;\n", (unsigned long)g_lit[i].len + 1, i);
        return;
    }
    c_string_literal(&cs, g_lit[i].data, g_lit[i].len);
    buf_printf(b, "const struct { STR_HEAD char d[%lu]; } L%d = { STR_INIT(%lu), %s };\n", (unsigned long)g_lit[i].len + 1, i,
         (unsigned long)g_lit[i].len, cs.p);
    free(cs.p);
}
/* Makes the per-literal arrays as large as the literal pool. */
static void pack_grow_literals(PackState *p) {
    if (p->lcap < g_nlit) {
        int nc = p->lcap ? p->lcap : 1024;
        while (nc < g_nlit)
            nc *= 2;
        p->ltu = (int *)realloc(p->ltu, nc * sizeof(int));
        p->lseen = (int *)realloc(p->lseen, nc * sizeof(int));
        if (!p->ltu || !p->lseen)
            exit(1);
        memset(p->ltu + p->lcap, 0, (nc - p->lcap) * sizeof(int));
        memset(p->lseen + p->lcap, 0, (nc - p->lcap) * sizeof(int));
        p->lcap = nc;
    }
}
/* Looks for the shared names and the literals in a piece of code (what is in strings and in comments is skipped). With commit == 0 it returns
   the size that the declarations of the names that the file does not have yet would add (an upper bound); with commit it records the names. */
static size_t pack_scan_names(PackState *p, const char *t, size_t n, int commit) {
    size_t i = 0, add = 0;
    int cur = p->ntu + 1;
    while (i < n) {
        char c = t[i];
        if (c == '"' || c == '\'') {
            i++;
            while (i < n && t[i] != c) {
                if (t[i] == '\\')
                    i++;
                i++;
            }
            i++;
            continue;
        }
        if (c == '/' && i + 1 < n && t[i + 1] == '*') {
            i += 2;
            while (i + 1 < n && !(t[i] == '*' && t[i + 1] == '/'))
                i++;
            i += 2;
            continue;
        }
        if (c >= '0' && c <= '9') {
            while (i < n && (isalnum((unsigned char)t[i]) || t[i] == '_' || t[i] == '.'))
                i++;
            continue;
        }
        if (isalpha((unsigned char)c) || c == '_') {
            size_t s = i, len;
            int kind;
            while (i < n && (isalnum((unsigned char)t[i]) || t[i] == '_'))
                i++;
            len = i - s;
            if (len == 3 && !memcmp(t + s, "LIT", 3) && i < n && t[i] == '(') {
                int L = 0;
                size_t q = i + 1;
                while (q < n && t[q] >= '0' && t[q] <= '9')
                    L = L * 10 + (t[q++] - '0');
                if (L < p->lcap && p->lseen[L] != cur) {
                    if (!commit) {
                        Buf b = {0, 0, 0};
                        pack_literal(&b, L, !p->ltu[L]);
                        add += b.n;
                        free(b.p);
                    } else {
                        Buf b = {0, 0, 0};
                        int def = !p->ltu[L];
                        pack_literal(&b, L, def);
                        p->pre += b.n;
                        free(b.p);
                        p->lseen[L] = cur;
                        if (def)
                            p->ltu[L] = cur;
                        if (p->nlu == p->clu) {
                            p->clu = p->clu ? p->clu * 2 : 256;
                            p->lu = (int *)realloc(p->lu, p->clu * sizeof(int));
                            p->ld = (unsigned char *)realloc(p->ld, p->clu);
                        }
                        p->lu[p->nlu] = L;
                        p->ld[p->nlu++] = (unsigned char)def;
                    }
                }
                continue;
            }
            kind = pack_name_kind(t + s, len);
            if (kind) {
                char *id = (char *)xmalloc(len + 1);
                memcpy(id, t + s, len);
                id[len] = 0;
                if (strmap_get(&p->ids, id) >= 0)
                    free(id);
                else if (!commit) {
                    add += pack_declaration_size(len, kind);
                    free(id);
                } else {
                    strmap_put(&p->ids, id, 1);
                    p->pre += pack_declaration_size(len, kind);
                }
            }
            continue;
        }
        i++;
    }
    return add;
}
/* Closes the C file in progress: writes the includes, the literals it defines, the declarations of the shared
   names it uses, then its code. Resets the state for the next file. */
static void pack_write_file(PackState *p) {
    int k, i;
    char *name;
    FILE *f;
    unsigned h;
    if (!p->body.n && !p->nlu)
        return;
    k = ++p->ntu;
    name = format_alloc("%s.%d.c", p->base, k);
    f = fopen(name, "wb");
    if (!f) {
        fprintf(stderr, "conceptc: cannot write %s\n", name);
        exit(1);
    }
    fprintf(f, "/* generated by conceptc: part %d */\n", k);
    if (k == 1)
        fputs("#define CC_OWNER 1\n", f);
    fprintf(f, "#include \"%s\"\n", p->hdr);
    for (i = 0; i < p->nlu; i++) {
        Buf b = {0, 0, 0};
        pack_literal(&b, p->lu[i], p->ld[i]);
        fputs(b.p, f);
        free(b.p);
    }
    if (p->ids.k)
        for (h = 0; h <= p->ids.mask; h++)
            if (p->ids.k[h]) {
                Buf b = {0, 0, 0};
                size_t l = strlen(p->ids.k[h]);
                pack_declaration(&b, p->ids.k[h], l, pack_name_kind(p->ids.k[h], l));
                fputs(b.p, f);
                free(b.p);
                free(p->ids.k[h]);
            }
    free(p->ids.k);
    free(p->ids.v);
    memset(&p->ids, 0, sizeof p->ids);
    fputc('\n', f);
    if (p->body.n)
        fwrite(p->body.p, 1, p->body.n, f);
    fclose(f);
    p->files = (char **)realloc(p->files, k * sizeof(char *));
    p->files[k - 1] = name;
    p->body.n = 0;
    if (p->body.p)
        p->body.p[0] = 0;
    p->pre = 0;
    p->nlu = 0;
}
static void pack_add_piece(PackState *p, const char *t,
                   size_t n) { /* a piece of code goes to the file in progress, or to a new file when it does not fit */
    size_t add;
    pack_grow_literals(p);
    add = pack_scan_names(p, t, n, 0);
    if (p->body.n && p->body.n + p->pre + n + add + 200 > g_maxc)
        pack_write_file(p);
    pack_scan_names(p, t, n, 1);
    buf_put(&p->body, t, n);
}
/* Only workers (the module standard.lib.thread) run the program's code in other threads. Without them the runtime state is plain
   static data: thread-local variables are slow on Windows (gcc emulates them with a function call per access). */
static int program_uses_threads(void) {
    int i;
    for (i = 0; i < g_nmods; i++)
        if (strstr(g_mods[i], "thread"))
            return 1;
    return 0;
}
/* Writes <out>.h: the runtime (and the optional native, regex and async parts), shared by all the C files. */
static void pack_write_header(PackState *p) {
    char *path = format_alloc("%s.h", p->base);
    int i;
    FILE *f = fopen(path, "wb");
    if (!f) {
        fprintf(stderr, "conceptc: cannot write %s\n", path);
        exit(1);
    }
    fprintf(
        f,
        "/* generated by conceptc: the runtime, shared by the C files of the program */\n#ifndef CONCEPTC_PROGRAM_H\n#define CONCEPTC_PROGRAM_H\n#define CC_MULTI 1\n");
    if (!program_uses_threads())
        fputs("#define CC_NO_TLS 1\n", f);
    for (i = 0; RT_LINES[i]; i++)
        fputs(RT_LINES[i], f);
    if (g_native_used)
        for (i = 0; NATIVE_LINES[i]; i++)
            fputs(NATIVE_LINES[i], f);
    if (find_class("RegExp") || g_regex)
        for (i = 0; REGEX_LINES[i]; i++)
            fputs(REGEX_LINES[i], f);
    if (g_async)
        for (i = 0; ASYNC_LINES[i]; i++)
            fputs(ASYNC_LINES[i], f);
    fprintf(f, "\n#define LIT(i) mkp(T_S, (void *)&L##i)\n#endif\n");
    fclose(f);
}

/* Writes the whole C program to f (or, with --max-c-size, to <out>.h and <out>.N.c): the runtime, the string
   literals, the class tables, every method, the initializers and main(). Order matters: declarations first,
   then the methods in class order, then the glue that registers the classes. */
static void generate_c(FILE *f) {
    int multi = g_maxc > 0;
    PackState *pk = &g_pack;
    g_anyok = 0;
    Spill fn, head;
    int i, j, ninit = 0;
    Buf tb = {0, 0, 0};
    memset(&fn, 0, sizeof fn);
    memset(&head, 0, sizeof head);
    Class *mainc = find_class("Main");
    if (!mainc)
        compile_error(1, "no class Main (the program starts with the constructor of class Main)");
    if (mainc->ctor < 0)
        compile_error(mainc->line, "class Main needs a constructor Main()");
    /* the member initializers of every class (inherited ones included) run in __init__, before the constructor */
    for (i = 0; i < g_ncls; i++) {
        Class *c = &g_cls[i];
        Node *inits = new_node(S_BLOCK, c->line);
        for (j = 0; j < c->nf; j++) {
            Node *a, *me, *th;
            field_id(c->f[j].name);
            if (!c->f[j].init)
                continue;
            th = new_node(N_ID, c->line);
            th->s = "this";
            me = new_node(N_MEMBER, c->line);
            me->a = th;
            me->s = c->f[j].name;
            a = new_node(N_ASG, c->line);
            a->s = "=";
            a->a = me;
            a->b = c->f[j].init;
            {
                Node *s = new_node(S_EXPR, c->line);
                s->a = a;
                node_add(inits, s);
            }
        }
        if (inits->nl) {
            Method m;
            memset(&m, 0, sizeof m);
            m.name = "__init__";
            m.body = inits;
            m.line = c->line;
            c->m = (Method *)realloc(c->m, (c->nm + 1) * sizeof(Method));
            c->m[c->nm++] = m;
            c->hasinit = 1;
            if (g_anyok && g_anync == g_ncls)
                strmap_put(&g_anym, "__init__", 1);
            else
                g_anyok = 0; /* the sets only gain this name */
        }
        for (j = 0; j < c->nm; j++)
            method_id(c->m[j].name);
        for (j = 0; j < c->nm; j++) {
            if (c->m[j].impl)
                continue; /* inherited: compiled with its own class */
            if (multi) {
                Buf mb = {0, 0, 0};
                g_file = c->file;
                g_trk_on = 1;
                gen_method(&mb, c, &c->m[j], 0);
                g_trk_on = 0;
                release_tracked_strings();
                {
                    const char *q = mb.p ? mb.p : "";
                    for (;;) {
                        const char *e = strstr(q, "/*@@*/\n");
                        if (!e) {
                            if (*q)
                                pack_add_piece(pk, q, strlen(q));
                            break;
                        }
                        pack_add_piece(pk, q, (size_t)(e - q) + 7);
                        q = e + 7;
                    }
                }
                free(mb.p);
                continue;
            }
            buf_printf(&head.b, "static V m_%s_%s(V self, int argc, V *argv);\n", c->name, c->m[j].name);
            g_file = c->file;
            g_trk_on = 1;
            gen_method(&fn.b, c, &c->m[j], 0);
            g_trk_on = 0;
            release_tracked_strings();
            spill_flush_if_big(&fn);
            spill_flush_if_big(&head);
        }
        if (!multi)
            buf_printf(&head.b, "static Cls ci_%s;\nstatic V new_%s(int argc, V *argv);\nstatic V alloc_%s(void);\n", c->name, c->name, c->name);
    }
    if (!multi) {
        fprintf(f, "/* generated by conceptc */\n");
        if (!program_uses_threads())
            fputs("#define CC_NO_TLS 1\n", f);
        for (i = 0; RT_LINES[i]; i++)
            fputs(RT_LINES[i], f);
        if (g_native_used)
            for (i = 0; NATIVE_LINES[i]; i++)
                fputs(NATIVE_LINES[i], f);
        if (find_class("RegExp") || g_regex)
            for (i = 0; REGEX_LINES[i]; i++)
                fputs(REGEX_LINES[i], f);
        if (g_async)
            for (i = 0; ASYNC_LINES[i]; i++)
                fputs(ASYNC_LINES[i], f);
        fprintf(f, "\n/* ---- string literals ---- */\n#define LIT(i) mkp(T_S, (void *)&L##i)\n");
        for (i = 0; i < g_nlit; i++) {
            Buf cs = {0, 0, 0};
            c_string_literal(&cs, g_lit[i].data, g_lit[i].len);
            fprintf(f, "static const struct { STR_HEAD char d[%lu]; } L%d = { STR_INIT(%lu), %s };\n",
                    (unsigned long)g_lit[i].len + 1, i, (unsigned long)g_lit[i].len, cs.p);
        }
        fprintf(f, "\n/* ---- declarations ---- */\n");
        spill_write(&head, f);
        fprintf(f, "\n/* ---- methods ---- */\n");
        spill_write(&fn, f);
    }
    for (i = 0; i < g_ncls; i++) {
        Buf ab = {0, 0, 0};
        const char *st = multi ? "" : "static ";
        if (multi)
            buf_printf(&ab, "Cls ci_%s;\n", g_cls[i].name);
        buf_printf(
            &ab,
            "%sV alloc_%s(void) {\n    V self = mkp(T_O, obj_alloc(&ci_%s));\n    V r; (void)r;\n%s    return self;\n}\n%sV new_%s(int argc, V *argv) {\n    V self = alloc_%s();\n    V r = m_%s_%s(self, argc, argv);\n    dec(r);\n    return self;\n}\n\n",
            st, g_cls[i].name, g_cls[i].name,
            g_cls[i].hasinit ? format_alloc("    r = m_%s___init__(self, 0, NULL); dec(r);\n", g_cls[i].name) : "", st, g_cls[i].name,
            g_cls[i].name, g_cls[i].name, g_cls[i].name);
        if (multi)
            pack_add_piece(pk, ab.p, ab.n);
        else
            fputs(ab.p, f);
        free(ab.p);
    }
    for (i = 0; i < g_ncls; i++) {
        for (j = 0; j < g_cls[i].nf; j++)
            field_id(g_cls[i].f[j].name);
        for (j = 0; j < g_cls[i].npr; j++)
            field_id(g_cls[i].pr[j].name);
    } /* every member must have an id (modules look members up by name) */
    buf_puts(&tb, "static const char *MNAMES[] = {");
    for (i = 0; i < g_nmid; i++)
        buf_printf(&tb, "\"%s\", ", g_mid[i]);
    buf_puts(&tb, "0 };\n");
    buf_puts(&tb, "static void init_classes(void) {\n    int i;\n");
    buf_printf(&tb, "    g_mnames = MNAMES; g_nmnames = %d; g_fid_msg = %d;\n", g_nmid, field_id("message"));
    for (i = 0; i < g_ncls; i++) {
        Class *c = &g_cls[i];
        Buf cb = {0, 0, 0};
        g_file = c->file; /* errors are reported with the file of the class */
        buf_printf(&cb, "    ci_%s.name = \"%s\"; ci_%s.nf = %d;\n", c->name, c->name, c->name, c->nf);
        {
            Buf ab = {0, 0, 0};
            int q;
            buf_puts(&ab, "|");
            for (q = 0; q < g_ncls; q++)
                if (isancestor(&g_cls[q], c))
                    buf_printf(&ab, "%s|", g_cls[q].name);
            buf_printf(&cb, "    ci_%s.anc = \"%s\";\n", c->name, ab.p);
            free(ab.p);
        }
        buf_printf(&cb, "    ci_%s.fmap = (int *)malloc(%d * sizeof(int)); for (i = 0; i < %d; i++) ci_%s.fmap[i] = -1;\n", c->name,
             g_nfid ? g_nfid : 1, g_nfid ? g_nfid : 1, c->name);
        for (j = 0; j < c->nf; j++)
            buf_printf(&cb, "    ci_%s.fmap[%d] = %d;\n", c->name, field_id(c->f[j].name), j);
        buf_printf(&cb, "    ci_%s.mtab = (Fn *)calloc(%d, sizeof(Fn));\n", c->name, g_nmid ? g_nmid : 1);
        if (c->npr) {
            buf_printf(
                &cb,
                "    ci_%s.pget = (Fn *)calloc(%d, sizeof(Fn)); ci_%s.pset = (Fn *)calloc(%d, sizeof(Fn)); ci_%s.pgs = (int *)malloc(%d * sizeof(int)); ci_%s.pss = (int *)malloc(%d * sizeof(int));\n",
                c->name, g_nfid, c->name, g_nfid, c->name, g_nfid, c->name, g_nfid);
            buf_printf(&cb, "    for (i = 0; i < %d; i++) ci_%s.pgs[i] = ci_%s.pss[i] = -1;\n", g_nfid, c->name, c->name);
            for (j = 0; j < c->npr; j++) {
                Prop *p = &c->pr[j];
                if (class_has_field(c, p->name))
                    compile_error(p->line, "%s is both a member and a property of class %s", p->name, c->name);
                if (p->get && !strcmp(p->get, p->name)) {
                    /* get X for property X: the interpreter accepts it but loops when the property is read; here the property has
                       no getter, so reading it is a run-time error */
                    report_warning(c->file ? c->file : g_file, p->line, 10016, "Property '%s' is its own getter (reading it is an error)", p->name);
                } else if (p->get) {
                    int k, slot = -1;
                    for (k = 0; k < c->nf; k++)
                        if (!strcmp(c->f[k].name, p->get))
                            slot = k;
                    if (slot >= 0)
                        buf_printf(&cb, "    ci_%s.pgs[%d] = %d;\n", c->name, field_id(p->name), slot);
                    else if (find_method(c, p->get))
                        buf_printf(&cb, "    ci_%s.pget[%d] = m_%s_%s;\n", c->name, field_id(p->name), method_impl_class(c, find_method(c, p->get)), p->get);
                    else
                        compile_error(p->line, "the getter '%s' of property %s is not a member or method of class %s", p->get, p->name, c->name);
                }
                if (p->set && !strcmp(p->set, p->name)) {
                    report_warning(c->file ? c->file : g_file, p->line, 10016, "Property '%s' is its own setter (assigning it is an error)", p->name);
                } else if (p->set) {
                    int k, slot = -1;
                    for (k = 0; k < c->nf; k++)
                        if (!strcmp(c->f[k].name, p->set))
                            slot = k;
                    if (slot >= 0) {
                        buf_printf(&cb, "    ci_%s.pss[%d] = %d;\n", c->name, field_id(p->name), slot);
                        continue;
                    } /* the setter is a member: the value is stored in it */
                    if (!find_method(c, p->set))
                        compile_error(p->line, "the setter '%s' of property %s is not a member or method of class %s", p->set, p->name, c->name);
                    buf_printf(&cb, "    ci_%s.pset[%d] = m_%s_%s;\n", c->name, field_id(p->name), method_impl_class(c, find_method(c, p->set)), p->set);
                }
            }
        }
        for (j = 0; j < c->nm; j++)
            buf_printf(&cb, "    ci_%s.mtab[%d] = m_%s_%s;\n", c->name, method_id(c->m[j].name), method_impl_class(c, &c->m[j]), c->m[j].name);
        {
            Method *fm = find_method(c, "finalize");
            if (fm && !fm->st && fm->np == 0)
                buf_printf(&cb, "    ci_%s.fin = m_%s_finalize;\n", c->name, method_impl_class(c, fm));
        }
        {
            int oi, any = 0;
            for (oi = 0; oi < NOVD; oi++) {
                char nm[16];
                snprintf(nm, sizeof nm, "__op_%s", OVD[oi].mn);
                if (find_method(c, nm))
                    any = 1;
            }
            if (any) {
                buf_printf(&cb, "    ci_%s.ops = (Fn *)calloc(OV_N, sizeof(Fn));\n", c->name);
                for (oi = 0; oi < NOVD; oi++) {
                    char nm[16];
                    Method *mm;
                    snprintf(nm, sizeof nm, "__op_%s", OVD[oi].mn);
                    mm = find_method(c, nm);
                    if (mm)
                        buf_printf(&cb, "    ci_%s.ops[%d] = m_%s_%s;\n", c->name, oi, method_impl_class(c, mm), nm);
                }
            }
        }
        if (multi) { /* the initializer of the class is a function of its own, so that it can go to any file */
            Buf fb = {0, 0, 0};
            buf_printf(&fb, "void init_cls_%d(void) {\n    int i;\n", ninit);
            buf_puts(&fb, cb.p);
            buf_puts(&fb, "}\n\n");
            pack_add_piece(pk, fb.p, fb.n);
            free(fb.p);
            buf_printf(&tb, "    init_cls_%d();\n", ninit++);
        } else {
            buf_puts(&tb, cb.p);
            fputs(tb.p, f);
            tb.n = 0;
            tb.p[0] = 0;
        }
        free(cb.p);
    }
    buf_puts(&tb, "}\n\n");
    if (g_native_used) {
        buf_puts(&tb, "static const char *const FIDN[] = { ");
        for (i = 0; i < g_nfid; i++)
            buf_printf(&tb, "\"%s\", ", g_fid[i]);
        buf_puts(&tb, "0 };\nstatic const NClassReg NCLS[] = { ");
        for (i = 0; i < g_ncls; i++)
            buf_printf(&tb, "{ \"%s\", new_%s, alloc_%s }, ", g_cls[i].name, g_cls[i].name, g_cls[i].name);
        buf_puts(&tb, "{ 0, 0, 0 } };\n");
        { /* the parameters of every method (INVOKE_COUNT_DELEGATE_PARAMS) */
            int k, j2;
            buf_puts(&tb, "static const NMPar NMPAR[] = { ");
            for (i = 0; i < g_ncls; i++)
                for (k = 0; k < g_cls[i].nm; k++) {
                    Method *mm = &g_cls[i].m[k];
                    int mn = 0;
                    if (mm->impl)
                        continue; /* inherited: the function belongs to the parent */
                    for (j2 = 0; j2 < mm->np; j2++)
                        if (!mm->params[j2].def)
                            mn = j2 + 1;
                    buf_printf(&tb, "{ m_%s_%s, %d, %d }, ", g_cls[i].name, mm->name, mm->np, mn);
                }
            buf_puts(&tb, "{ 0, 0, 0 } };\n\n");
        }
    }
    buf_puts(
        &tb,
        "int main(int argc, char **argv) {\n    V m;\n    g_argc = argc; g_argv = argv;\n    g_tty = RT_ISATTY(stdout);\n    init_classes();\n");
    if (g_native_used) {
        Buf mp = {0, 0, 0};
        c_string_literal(&mp, g_modpath, strlen(g_modpath));
        buf_printf(&tb, "    n_init(argv[0], %s, FIDN, %d, NCLS, %d, NMPAR, (int)(sizeof NMPAR / sizeof NMPAR[0]) - 1);\n", mp.p, g_nfid, g_ncls);
        for (i = 0; i < g_nmods; i++)
            buf_printf(&tb, "    n_load(\"%s\", %d);\n", g_mods[i], g_modopt[i]);
    }
    buf_puts(&tb, "    m = new_Main(0, NULL);\n    dec(m);\n    gc_collect();\n");
    if (g_native_used)
        buf_puts(&tb, "    n_done();\n");
    buf_puts(&tb, "    fflush(stdout);\n    return 0;\n}\n");
    if (!multi) {
        fputs(tb.p, f);
        free(tb.p);
        return;
    }
    pack_add_piece(pk, tb.p, tb.n);
    free(tb.p);
    pack_grow_literals(pk);
    for (i = 0; i < g_nlit; i++)
        if (!pk->ltu[i]) { /* the literals that no method uses */
            Buf lb = {0, 0, 0};
            pack_literal(&lb, i, 1);
            pack_add_piece(pk, lb.p, lb.n);
            free(lb.p);
            pk->ltu[i] = pk->ntu + 1;
        }
    pack_write_file(pk);
    pack_write_header(pk);
}

/* ------------------------------------------------------------ concept.ini and the Windows icon */
/* The interpreter keeps its directories in concept.ini ([Paths] Include= and Library=). When --include-path or --module-path
   is not given, the same file is read here. It is looked for next to the conceptc executable, then (as the interpreter's own
   tools do) in <prefix>/etc, /usr/local/etc, /usr/etc, /etc and the current directory. A value that starts with '.' is
   relative to the directory of the executable. */
#include <stdint.h>
#ifdef _WIN32
__declspec(dllimport) unsigned long __stdcall GetModuleFileNameA(void *, char *, unsigned long);
#else
#include <unistd.h>
#endif
static char *g_exedir = 0;  /* directory of the conceptc executable, with a trailing slash ("" when unknown) */
static char *g_inifile = 0; /* the concept.ini that was used */
static void find_exedir(const char *argv0) {
    char buf[4096];
    size_t n = 0, i;
    buf[0] = 0;
#ifdef _WIN32
    n = (size_t)GetModuleFileNameA(0, buf, (unsigned long)sizeof buf - 1);
#else
    {
        ssize_t r = readlink("/proc/self/exe", buf, sizeof buf - 1);
        n = r > 0 ? (size_t)r : 0;
    }
    if (!n && argv0 && strchr(argv0, '/')) {
        snprintf(buf, sizeof buf, "%s", argv0);
        n = strlen(buf);
    }
#endif
    buf[n] = 0;
    for (i = n; i > 0; i--)
        if (buf[i - 1] == '/' || buf[i - 1] == '\\')
            break;
    buf[i] = 0;
    g_exedir = arena_strdup(buf);
}
/* the value of key in [section], read like the interpreter does: ';' starts a comment (outside quotes), the quote marks are
   removed, leading blanks and the blanks at the end of the value are dropped. Returns 0 when the key is not there. */
static char *ini_get(const char *path, const char *section, const char *key) {
    FILE *f = fopen(path, "rb");
    char *buf, *res = 0;
    long n;
    size_t i, len;
    int in_sec = 0;
    if (!f)
        return 0;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = (char *)xmalloc((size_t)n + 1);
    if (n > 0 && fread(buf, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        return 0;
    }
    fclose(f);
    len = (size_t)n;
    i = 0;
    if (len >= 3 && (unsigned char)buf[0] == 0xEF && (unsigned char)buf[1] == 0xBB && (unsigned char)buf[2] == 0xBF)
        i = 3;
    while (i < len) {
        size_t e = i, s;
        int q = 0;
        while (e < len && buf[e] != '\n' && buf[e] != '\r') {
            if (buf[e] == '"')
                q = !q;
            if (buf[e] == ';' && !q)
                break;
            e++;
        } /* e: end of the useful part of the line */
        s = i;
        while (s < e && (buf[s] == ' ' || buf[s] == '\t'))
            s++;
        if (s < e && buf[s] == '[') {
            size_t c = s + 1;
            while (c < e && buf[c] != ']')
                c++;
            in_sec = (c - s - 1 == strlen(section) && !strncmp(buf + s + 1, section, c - s - 1));
        } else if (in_sec && s < e) {
            size_t k = s;
            while (k < e && buf[k] != '=')
                k++;
            if (k < e) {
                size_t ke = k, kn = strlen(key);
                while (ke > s && (buf[ke - 1] == ' ' || buf[ke - 1] == '\t'))
                    ke--;
                if (ke - s == kn && !strncmp(buf + s, key, kn)) {
                    Buf v = {0, 0, 0};
                    size_t p = k + 1;
                    while (p < e && (buf[p] == ' ' || buf[p] == '\t'))
                        p++;
                    for (; p < e; p++)
                        if (buf[p] != '"')
                            buf_put(&v, buf + p, 1);
                    while (v.n && (v.p[v.n - 1] == ' ' || v.p[v.n - 1] == '\t'))
                        v.p[--v.n] = 0;
                    res = v.p ? v.p : arena_strdup("");
                    break;
                }
            }
        }
        i = e;
        while (i < len && buf[i] != '\n' && buf[i] != '\r')
            i++; /* skip the comment */
        while (i < len && (buf[i] == '\n' || buf[i] == '\r'))
            i++;
    }
    free(buf);
    return res;
}
/* Can the file be opened for reading? */
static int file_exists(const char *p) {
    FILE *f = fopen(p, "rb");
    if (f) {
        fclose(f);
        return 1;
    }
    return 0;
}
/* Looks for concept.ini: the current directory, then next to the executable. */
static char *find_ini(void) {
    char *c[8];
    int n = 0, i;
    if (g_exedir && *g_exedir) {
        c[n++] = format_alloc("%sconcept.ini", g_exedir);
        c[n++] = format_alloc("%s../etc/concept.ini", g_exedir);
    }
#ifndef _WIN32
    c[n++] = arena_strdup("/usr/local/etc/concept.ini");
    c[n++] = arena_strdup("/usr/etc/concept.ini");
    c[n++] = arena_strdup("/etc/concept.ini");
#endif
    c[n++] = arena_strdup("concept.ini");
    for (i = 0; i < n; i++)
        if (file_exists(c[i]))
            return c[i];
    return 0;
}
/* fills in the include and module paths from concept.ini when they were not given */
static void ini_defaults(void) {
    char *ini, *v;
    if (*g_incpath && *g_modpath)
        return;
    ini = find_ini();
    if (!ini)
        return;
    g_inifile = ini;
    if (!*g_incpath && (v = ini_get(ini, "Paths", "Include")) != 0 && *v)
        g_incpath = *v == '.' ? format_alloc("%s%s", g_exedir, v) : v;
    if (!*g_modpath && (v = ini_get(ini, "Paths", "Library")) != 0 && *v)
        g_modpath = *v == '.' ? format_alloc("%s%s", g_exedir, v) : v;
}

/* ---- icons: read from an .ico file or from the resources of an executable (runsafe.exe), written as a COFF object that
   holds the .rsrc section (what windres makes), so that the linker puts the icon in the program ---- */
typedef struct {
    unsigned char w, h, colors;
    unsigned planes, bits;
    uint32_t size;
    unsigned char *data;
} Icon;
/* Little endian readers and writers (the .ico and PE formats are little endian). */
static unsigned rd16(const unsigned char *p) {
    return (unsigned)p[0] | ((unsigned)p[1] << 8);
}
static uint32_t rd32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void wr16(unsigned char *p, unsigned v) {
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
}
static void wr32(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16);
    p[3] = (unsigned char)(v >> 24);
}
/* Reads a whole binary file; the size goes to *n. NULL when it can not be read. */
static unsigned char *read_binary_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    unsigned char *b;
    long n;
    if (!f)
        return 0;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0) {
        fclose(f);
        return 0;
    }
    b = (unsigned char *)xmalloc((size_t)n + 1);
    if (fread(b, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        return 0;
    }
    fclose(f);
    *len = (size_t)n;
    return b;
}
/* Reads the images of a .ico file. */
static Icon *icons_from_ico(const unsigned char *b, size_t len, int *count) {
    unsigned n, i;
    Icon *ic;
    if (len < 6 || rd16(b) != 0 || rd16(b + 2) != 1)
        return 0;
    n = rd16(b + 4);
    if (!n || 6 + (size_t)n * 16 > len)
        return 0;
    ic = (Icon *)xmalloc(sizeof(Icon) * n);
    for (i = 0; i < n; i++) {
        const unsigned char *e = b + 6 + i * 16;
        uint32_t sz = rd32(e + 8), off = rd32(e + 12);
        if ((size_t)off + sz > len)
            return 0;
        ic[i].w = e[0];
        ic[i].h = e[1];
        ic[i].colors = e[2];
        ic[i].planes = rd16(e + 4);
        ic[i].bits = rd16(e + 6);
        ic[i].size = sz;
        ic[i].data = (unsigned char *)b + off;
    }
    *count = (int)n;
    return ic;
}
/* PE resources: a directory is { 16 bytes header, then entries of 8 bytes (name or id, offset) } */
typedef struct {
    const unsigned char *b;
    size_t len;
    uint32_t rva0, rsz, sec_va, sec_raw, sec_size;
} PE;
/* Converts a relative virtual address of a PE file to a file offset (0 when outside every section). */
static const unsigned char *pe_rva(const PE *p, uint32_t rva, uint32_t need) {
    if (rva < p->sec_va || (uint64_t)rva - p->sec_va + need > p->sec_size)
        return 0;
    if ((uint64_t)p->sec_raw + (rva - p->sec_va) + need > p->len)
        return 0;
    return p->b + p->sec_raw + (rva - p->sec_va);
}
/* Address and size of a data directory of a PE file. */
static const unsigned char *pe_dir(const PE *p, uint32_t off) {
    return off + 16 <= p->rsz ? pe_rva(p, p->rva0 + off, 16) : 0;
}
/* the entry with this id (or, with id < 0, the first one) of the directory at off: returns the offset it points to (high bit: a subdirectory) */
static int pe_find(const PE *p, uint32_t off, long id, uint32_t *out) {
    const unsigned char *d = pe_dir(p, off);
    unsigned nn, ni, i;
    if (!d)
        return 0;
    nn = rd16(d + 12);
    ni = rd16(d + 14);
    for (i = 0; i < ni; i++) {
        uint32_t eo = off + 16 + (nn + i) * 8;
        const unsigned char *e = pe_rva(p, p->rva0 + eo, 8);
        if (!e)
            return 0;
        if (id < 0 || (long)rd32(e) == id) {
            *out = rd32(e + 4);
            return 1;
        }
    }
    if (id < 0 && nn) {
        const unsigned char *e = pe_rva(p, p->rva0 + off + 16, 8);
        if (!e)
            return 0;
        *out = rd32(e + 4);
        return 1;
    }
    return 0;
}
static const unsigned char *pe_leaf(const PE *p, uint32_t type, long id,
                                    uint32_t *size) { /* the data of resource (type, id, first language) */
    uint32_t o, d1, d2;
    const unsigned char *de;
    if (!pe_find(p, 0, type, &o) || !(o & 0x80000000u))
        return 0;
    d1 = o & 0x7fffffffu;
    if (!pe_find(p, d1, id, &o) || !(o & 0x80000000u))
        return 0;
    d2 = o & 0x7fffffffu;
    if (!pe_find(p, d2, -1, &o) || (o & 0x80000000u))
        return 0;
    de = pe_rva(p, p->rva0 + o, 16);
    if (!de)
        return 0;
    *size = rd32(de + 4);
    return pe_rva(p, rd32(de), *size);
}
/* Extracts the icon group and icons from the resource section of a Windows executable (runsafe). */
static Icon *icons_from_pe(const unsigned char *b, size_t len, int *count) {
    PE p;
    uint32_t pe, nsec, opt, i;
    unsigned magic;
    const unsigned char *g;
    uint32_t gsz;
    unsigned n, k;
    Icon *ic;
    if (len < 0x40 || b[0] != 'M' || b[1] != 'Z')
        return 0;
    pe = rd32(b + 0x3c);
    if ((size_t)pe + 24 > len || memcmp(b + pe, "PE\0\0", 4))
        return 0;
    nsec = rd16(b + pe + 6);
    opt = pe + 24;
    magic = rd16(b + opt);
    {
        size_t dd = opt + (magic == 0x20b ? 112 : 96) + 2 * 8;
        if (dd + 8 > len)
            return 0;
        p.rva0 = rd32(b + dd);
        p.rsz = rd32(b + dd + 4);
    }
    if (!p.rva0)
        return 0;
    p.b = b;
    p.len = len;
    p.sec_va = 0;
    p.sec_size = 0;
    p.sec_raw = 0;
    for (i = 0; i < nsec; i++) {
        const unsigned char *s = b + opt + rd16(b + pe + 20) + i * 40;
        uint32_t va, vs, rs;
        if ((size_t)(s - b) + 40 > len)
            return 0;
        va = rd32(s + 12);
        vs = rd32(s + 8);
        rs = rd32(s + 16);
        if (p.rva0 >= va && p.rva0 < va + (vs > rs ? vs : rs)) {
            p.sec_va = va;
            p.sec_raw = rd32(s + 20);
            p.sec_size = vs > rs ? vs : rs;
            break;
        }
    }
    if (!p.sec_size)
        return 0;
    g = pe_leaf(&p, 14, -1, &gsz); /* RT_GROUP_ICON: the first group is the icon of the program */
    if (!g || gsz < 6 || rd16(g + 2) != 1)
        return 0;
    n = rd16(g + 4);
    if (!n || 6 + (size_t)n * 14 > gsz)
        return 0;
    ic = (Icon *)xmalloc(sizeof(Icon) * n);
    for (k = 0; k < n; k++) {
        const unsigned char *e = g + 6 + k * 14;
        uint32_t sz;
        const unsigned char *d = pe_leaf(&p, 3, (long)rd16(e + 12), &sz); /* RT_ICON */
        if (!d)
            return 0;
        ic[k].w = e[0];
        ic[k].h = e[1];
        ic[k].colors = e[2];
        ic[k].planes = rd16(e + 4);
        ic[k].bits = rd16(e + 6);
        ic[k].size = sz;
        ic[k].data = (unsigned char *)d;
    }
    *count = (int)n;
    return ic;
}
/* the icons of a file that is an .ico or a program (.exe, .dll) */
static Icon *icons_load(const char *path, int *count) {
    size_t len;
    unsigned char *b = read_binary_file(path, &len);
    Icon *ic;
    if (!b)
        return 0;
    ic = b[0] == 'M' && b[1] == 'Z' ? icons_from_pe(b, len, count) : icons_from_ico(b, len, count);
    return ic;
}
/* resource tree: types 3 (icons, ids 1..n) and 14 (one group, id 1), language 0x409 */
typedef struct {
    unsigned char *p;
    size_t n, cap;
} RBuf;
/* Appends bytes to a byte buffer (used while writing the resource object). */
static size_t rbuf_append(RBuf *r, size_t n) {
    size_t o = r->n;
    if (o + n > r->cap) {
        r->cap = (o + n) * 2 + 256;
        r->p = (unsigned char *)realloc(r->p, r->cap);
    }
    memset(r->p + o, 0, n);
    r->n = o + n;
    return o;
}
/* Writes a COFF object holding the icons as a .rsrc section; linking it gives the executable its icon. */
static int write_icon_obj(const char *path, Icon *ic, int n, int machine) {
    /* layout: root dir (type level, 2 entries) | one dir per type (name level) | language dirs | data entries | data */
    RBuf r = {0, 0, 0};
    size_t root, dtype3, dtype14, lg14, de14, *lg3, *de3, i, gdata, *idata;
    int *relo = 0, nrel = 0;
    unsigned char *coff;
    size_t rsz, relpos, symoff, tot;
    unsigned reltype, mach;
    uint32_t group_len = 6 + 14 * (uint32_t)n;
    FILE *f;
    switch (machine) {
        case 1:
            mach = 0x14c;
            reltype = 7;
            break;
        case 2:
            mach = 0x1c4;
            reltype = 2;
            break;
        case 3:
            mach = 0xaa64;
            reltype = 2;
            break;
        default:
            mach = 0x8664;
            reltype = 3;
    }
    lg3 = (size_t *)xmalloc(sizeof(size_t) * (size_t)n);
    de3 = (size_t *)xmalloc(sizeof(size_t) * (size_t)n);
    idata = (size_t *)xmalloc(sizeof(size_t) * (size_t)n);
    relo = (int *)xmalloc(sizeof(int) * ((size_t)n + 2));
    root = rbuf_append(&r, 16 + 2 * 8);
    dtype3 = rbuf_append(&r, 16 + (size_t)n * 8);
    dtype14 = rbuf_append(&r, 16 + 8);
    for (i = 0; i < (size_t)n; i++)
        lg3[i] = rbuf_append(&r, 16 + 8);
    lg14 = rbuf_append(&r, 16 + 8);
    for (i = 0; i < (size_t)n; i++)
        de3[i] = rbuf_append(&r, 16);
    de14 = rbuf_append(&r, 16);
    for (i = 0; i < (size_t)n; i++) {
        rbuf_append(&r, (4 - r.n % 4) % 4);
        idata[i] = rbuf_append(&r, ic[i].size);
        memcpy(r.p + idata[i], ic[i].data, ic[i].size);
    }
    rbuf_append(&r, (4 - r.n % 4) % 4);
    gdata = rbuf_append(&r, group_len);
    rbuf_append(&r, (4 - r.n % 4) % 4);
    /* directories: characteristics, time, version(4), named entries, id entries */
    wr16(r.p + root + 14, 2);
    wr32(r.p + root + 16, 3);
    wr32(r.p + root + 20, 0x80000000u | (uint32_t)dtype3);
    wr32(r.p + root + 24, 14);
    wr32(r.p + root + 28, 0x80000000u | (uint32_t)dtype14);
    wr16(r.p + dtype3 + 14, (unsigned)n);
    for (i = 0; i < (size_t)n; i++) {
        wr32(r.p + dtype3 + 16 + i * 8, (uint32_t)i + 1);
        wr32(r.p + dtype3 + 20 + i * 8, 0x80000000u | (uint32_t)lg3[i]);
    }
    wr16(r.p + dtype14 + 14, 1);
    wr32(r.p + dtype14 + 16, 1);
    wr32(r.p + dtype14 + 20, 0x80000000u | (uint32_t)lg14);
    for (i = 0; i < (size_t)n; i++) {
        wr16(r.p + lg3[i] + 14, 1);
        wr32(r.p + lg3[i] + 16, 0x409);
        wr32(r.p + lg3[i] + 20, (uint32_t)de3[i]);
    }
    wr16(r.p + lg14 + 14, 1);
    wr32(r.p + lg14 + 16, 0x409);
    wr32(r.p + lg14 + 20, (uint32_t)de14);
    for (i = 0; i < (size_t)n; i++) {
        wr32(r.p + de3[i], (uint32_t)idata[i]);
        wr32(r.p + de3[i] + 4, ic[i].size);
        relo[nrel++] = (int)de3[i];
    }
    wr32(r.p + de14, (uint32_t)gdata);
    wr32(r.p + de14 + 4, group_len);
    relo[nrel++] = (int)de14;
    /* the group: header, then 14 bytes per icon with the id of the icon resource in place of the file offset */
    wr16(r.p + gdata + 2, 1);
    wr16(r.p + gdata + 4, (unsigned)n);
    for (i = 0; i < (size_t)n; i++) {
        unsigned char *e = r.p + gdata + 6 + i * 14;
        e[0] = ic[i].w;
        e[1] = ic[i].h;
        e[2] = ic[i].colors;
        wr16(e + 4, ic[i].planes);
        wr16(e + 6, ic[i].bits);
        wr32(e + 8, ic[i].size);
        wr16(e + 12, (unsigned)i + 1);
    }
    rsz = r.n;
    relpos = 20 + 40 + rsz;
    symoff = relpos + (size_t)nrel * 10;
    tot = symoff + 18 + 4;
    coff = (unsigned char *)xmalloc(tot);
    wr16(coff, mach);
    wr16(coff + 2, 1);
    wr32(coff + 8, (uint32_t)symoff);
    wr32(coff + 12, 1);
    memcpy(coff + 20, ".rsrc", 5);
    wr32(coff + 20 + 16, (uint32_t)rsz);
    wr32(coff + 20 + 20, 60);
    wr32(coff + 20 + 24, (uint32_t)relpos);
    wr16(coff + 20 + 32, (unsigned)nrel);
    wr32(coff + 20 + 36, 0x40300040u);
    memcpy(coff + 60, r.p, rsz);
    for (i = 0; i < (size_t)nrel; i++) {
        unsigned char *e = coff + relpos + i * 10;
        wr32(e, (uint32_t)relo[i]);
        wr32(e + 4, 0);
        wr16(e + 8, reltype);
    }
    memcpy(coff + symoff, ".rsrc", 5);
    wr16(coff + symoff + 12, 1);
    coff[symoff + 16] = 3;       /* the section symbol: section 1, static */
    wr32(coff + symoff + 18, 4); /* the string table (only its size) */
    f = fopen(path, "wb");
    if (!f)
        return 0;
    fwrite(coff, 1, tot, f);
    fclose(f);
    return 1;
}
/* the icon for the programs of this compilation: --icon FILE, else the icon of runsafe.exe found next to concept.ini or conceptc,
   else conceptc.ico next to conceptc. Returns 0 when there is none. */
static Icon *find_icon(const char *explicit_path, int *count) {
    Icon *ic;
    char *c[8];
    int n = 0, i;
    char *dir = 0;
    if (explicit_path) {
        ic = icons_load(explicit_path, count);
        if (!ic)
            fprintf(stderr, "conceptc: warning: cannot read an icon from %s\n", explicit_path);
        return ic;
    }
    if (g_inifile) {
        size_t k = strlen(g_inifile);
        while (k > 0 && g_inifile[k - 1] != '/' && g_inifile[k - 1] != '\\')
            k--;
        dir = arena_strndup(g_inifile, k);
        c[n++] = format_alloc("%srunsafe.exe", dir);
    }
    if (g_exedir && *g_exedir) {
        c[n++] = format_alloc("%srunsafe.exe", g_exedir);
        c[n++] = format_alloc("%sconceptc.ico", g_exedir);
    }
    for (i = 0; i < n; i++) {
        ic = icons_load(c[i], count);
        if (ic)
            return ic;
    }
    return 0;
}

/* ------------------------------------------------------------ driver */
static char *read_whole_file(const char *path) {
    FILE *f = fopen(path, "rb");
    long n;
    char *b;
    if (!f) {
        fprintf(stderr, "conceptc: cannot open %s\n", path);
        exit(1);
    }
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    b = (char *)xmalloc((size_t)n + 1);
    if (fread(b, 1, (size_t)n, f) != (size_t)n) {
        fprintf(stderr, "conceptc: read error\n");
        exit(1);
    }
    fclose(f);
    if (n >= 3 && (unsigned char)b[0] == 0xEF && (unsigned char)b[1] == 0xBB && (unsigned char)b[2] == 0xBF)
        memmove(b, b + 3, (size_t)n - 2);
    return b;
}
/* Prints the command line help. */
static void print_usage(void) {
    fprintf(
        stderr,
        "conceptc - Concept to C compiler\n\n"
        "usage: conceptc [options] input.con\n"
        "  -o FILE            output file (default: input name; .exe for --os windows)\n"
        "  -S                 only write the C file (FILE, default input.c) and stop\n"
        "  --keep-c           keep the generated C file next to the output\n"
        "  --os linux|windows       target system  (default: the system running conceptc)\n"
        "  --target amd64|i386|arm|arm64   target processor (default: the processor running conceptc)\n"
        "  --cc \"COMMAND\"     C compiler command, e.g. \"zig cc -target x86-linux-gnu\"\n"
        "  --cflags \"FLAGS\"   extra flags for the C compiler\n"
        "  --include-path DIRS directories searched for \"include\" files (after the including file's own directory;\n"
        "                     ':' separated, ';' on Windows; CONCEPT_INCLUDE_PATH is searched too).\n"
        "                     Default: Include= in the [Paths] section of concept.ini\n"
        "  --icon FILE        Windows: the icon of the program, an .ico file or a program that has one (default: the icon of runsafe\n"
        "                     next to concept.ini, else conceptc.ico next to conceptc)\n"
        "  --no-icon          Windows: no icon\n"
        "  --max-func-size SIZE  a method with more C than this is cut in several functions (default with --max-c-size: 1/16 of it, 32k to 256k)\n"
        "  --max-c-size SIZE  cut the C code in files of at most SIZE bytes (500000, 800k, 4m, 1g): <out>.1.c, <out>.2.c ... and <out>.h.\n"
        "                     Each file is compiled on its own and the objects are linked (for programs too big for one C compiler run)\n"
        "  --no-trace         no call stack and line numbers in runtime errors (a little faster)\n"
        "  --module-path DIRS directories searched at run time for imported binary modules\n"
        "                     (':' separated, ';' on Windows; CONCEPT_MODULE_PATH is searched first).\n"
        "                     Default: Library= in the [Paths] section of concept.ini\n"
        "  -w, --no-warnings  do not print compile-time warnings\n"
        "  -Werror            treat warnings as errors\n"
        "  -Wextra            more warnings (local hides a member, not all paths return a value)\n"
        "  -O0|-O1|-O2|-O3    optimization level (default -O3)\n");
    exit(1);
}
/* File name without directory and without the extension (used for the default output name). */
static char *basename_noext(const char *p) {
    const char *s = p, *q;
    char *r;
    size_t n;
    for (q = p; *q; q++)
        if (*q == '/' || *q == '\\')
            s = q + 1;
    r = arena_strdup(s);
    n = strlen(r);
    while (n > 0 && r[n - 1] != '.')
        n--;
    if (n > 1)
        r[n - 1] = 0;
    return r;
}
static int parse_size(const char *a, size_t *out) { /* 500000, 800k, 4m, 1g */
    char *e;
    double v = strtod(a, &e);
    if (e != a && v > 0) {
        if (*e == 'k' || *e == 'K')
            v *= 1024.0, e++;
        else if (*e == 'm' || *e == 'M')
            v *= 1048576.0, e++;
        else if (*e == 'g' || *e == 'G')
            v *= 1073741824.0, e++;
        if ((*e == 'b' || *e == 'B') && !e[1])
            e++;
        if (!*e && v < 4e18) {
            *out = (size_t)v;
            if (*out < 1)
                *out = 1;
            return 1;
        }
    }
    fprintf(stderr, "conceptc: bad size %s (a size such as 500000, 800k, 4m or 1g)\n", a);
    return 0;
}
/* The driver: parse the options, read and parse the source (with includes), resolve classes, warnings,
   generate the C file(s), then call the C compiler (cc / zig / the compiler given with --cc) and link. */
int main(int argc, char **argv) {
    const char *in = 0, *out = 0, *os = 0, *target = 0, *cc = 0, *cflags = "", *opt = "-O3";
    int emit_only = 0, keep = 0, i, rc;
    const char *icon_path = 0;
    int no_icon = 0;
    char *src, *cpath, *exe, *cmd, *rsrc = 0;
    Toks T;
    Parser P;
    FILE *f;
    int win;
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-o") && i + 1 < argc)
            out = argv[++i];
        else if (!strcmp(argv[i], "-S"))
            emit_only = 1;
        else if (!strcmp(argv[i], "--keep-c"))
            keep = 1;
        else if (!strcmp(argv[i], "--os") && i + 1 < argc)
            os = argv[++i];
        else if (!strcmp(argv[i], "--target") && i + 1 < argc)
            target = argv[++i];
        else if (!strcmp(argv[i], "--cc") && i + 1 < argc)
            cc = argv[++i];
        else if (!strcmp(argv[i], "--cflags") && i + 1 < argc)
            cflags = argv[++i];
        else if (!strcmp(argv[i], "--module-path") && i + 1 < argc)
            g_modpath = argv[++i];
        else if (!strcmp(argv[i], "--include-path") && i + 1 < argc)
            g_incpath = argv[++i];
        else if (!strcmp(argv[i], "--icon") && i + 1 < argc)
            icon_path = argv[++i];
        else if (!strcmp(argv[i], "--no-icon"))
            no_icon = 1;
        else if (!strcmp(argv[i], "--max-c-size") && i + 1 < argc) {
            if (!parse_size(argv[++i], &g_maxc))
                return 1;
        } else if (!strcmp(argv[i], "--max-func-size") && i + 1 < argc) {
            if (!parse_size(argv[++i], &g_maxfn))
                return 1;
        } else if (!strcmp(argv[i], "--no-trace"))
            g_trace = 0;
        else if (!strcmp(argv[i], "-w") || !strcmp(argv[i], "--no-warnings"))
            g_warn_on = 0;
        else if (!strcmp(argv[i], "-Werror"))
            g_werror = 1;
        else if (!strcmp(argv[i], "-Wextra"))
            g_wextra = 1;
        else if (!strncmp(argv[i], "-O", 2) && strlen(argv[i]) == 3)
            opt = argv[i];
        else if (argv[i][0] == '-')
            print_usage();
        else
            in = argv[i];
    }
    if (!in)
        print_usage();
    if (getenv("CONCEPTC_OUTLINE")) {
        g_maxfn = (size_t)atol(getenv("CONCEPTC_OUTLINE"));
        if (g_maxfn < 1)
            g_maxfn = 1;
        g_ol_force = 1;
    } /* tests */
    else if (!g_maxfn && g_maxc) {
        g_maxfn = g_maxc / 16;
        if (g_maxfn < 32768)
            g_maxfn = 32768;
        if (g_maxfn > 262144)
            g_maxfn = 262144;
    }
    find_exedir(argv[0]);
    ini_defaults();
    g_file = in;
    g_incdone = (char **)malloc(sizeof(char *)); /* the main file counts as included (a file that includes it back is ignored) */
    g_incdone[0] = file_key(in);
    g_nincdone = 1;
#ifdef _WIN32
    if (!os)
        os = "windows";
#else
    if (!os)
        os = "linux";
#endif
    win = !strcmp(os, "windows");
    if (strcmp(os, "windows") && strcmp(os, "linux")) {
        fprintf(stderr, "conceptc: unknown --os %s\n", os);
        return 1;
    }
    if (target && strcmp(target, "amd64") && strcmp(target, "i386") && strcmp(target, "arm") && strcmp(target, "arm64")) {
        fprintf(stderr, "conceptc: unknown --target %s\n", target);
        return 1;
    }

    src = read_whole_file(in);
    memset(&T, 0, sizeof T);
    tokenize(&T, src, 1);
    report_memory("lexed");
    load_builtin_constants(&T);
    if (T.cap > T.n + 1) {
        T.t = (Tok *)realloc(T.t, (T.n + 1) * sizeof(Tok));
        T.cap = T.n + 1;
    }
    P.T = &T;
    parse_program(&P);
    report_memory("parsed");
    free(T.t);
    T.t = 0;
    T.n = T.cap = T.p = 0; /* the tokens are not needed any more: the syntax tree has everything */
    load_builtin_classes(src);
    resolve_inheritance();
    report_memory("flattened");
    run_warnings();
    report_memory("warned");
    if (g_werror && g_nwarn) {
        fprintf(stderr, "conceptc: %d warning(s) treated as errors (-Werror)\n", g_nwarn);
        return 1;
    }
    if (!out) {
        char *b = basename_noext(in);
        out = emit_only ? format_alloc("%s.c", b) : (win ? format_alloc("%s.exe", b) : b);
    }
    cpath = emit_only ? (char *)out : format_alloc("%s.c", out);
    if (g_maxc) { /* several C files: <base>.1.c, <base>.2.c ... and <base>.h */
        size_t bl = strlen(cpath), k;
        g_pack.base = arena_strdup(cpath);
        if (bl > 2 && !strcmp(cpath + bl - 2, ".c"))
            g_pack.base[bl - 2] = 0;
        for (k = strlen(g_pack.base); k > 0 && g_pack.base[k - 1] != '/' && g_pack.base[k - 1] != '\\'; k--)
            ;
        g_pack.hdr = format_alloc("%s.h", g_pack.base + k);
        generate_c(0);
        report_memory("generated");
        if (emit_only) {
            fprintf(stderr, "conceptc: %d C files: %s.1.c ... %s.%d.c and %s.h\n", g_pack.ntu, g_pack.base, g_pack.base, g_pack.ntu, g_pack.base);
            return 0;
        }
    } else {
        f = fopen(cpath, "wb");
        if (!f) {
            fprintf(stderr, "conceptc: cannot write %s\n", cpath);
            return 1;
        }
        generate_c(f);
        report_memory("generated");
        fclose(f);
        if (emit_only)
            return 0;
    }

    if (!cc) {
        if (!target) {
#ifdef _WIN32
            cc = "gcc";
#else
            cc = "cc";
#endif
        } else if (!win) {
            cc = !strcmp(target, "amd64")  ? "gcc -m64"
                 : !strcmp(target, "i386") ? "gcc -m32"
                 : !strcmp(target, "arm")  ? "arm-linux-gnueabihf-gcc"
                                           : "aarch64-linux-gnu-gcc";
        } else {
            cc = !strcmp(target, "amd64")  ? "x86_64-w64-mingw32-gcc"
                 : !strcmp(target, "i386") ? "i686-w64-mingw32-gcc"
                 : !strcmp(target, "arm")  ? "armv7-w64-mingw32-gcc"
                                           : "aarch64-w64-mingw32-gcc";
        }
    }
    exe = (char *)out;
    if (win && !no_icon) { /* the icon of the program */
        int nic = 0;
        Icon *ic = find_icon(icon_path, &nic);
        if (ic && nic > 0) {
            int machine = target ? (!strcmp(target, "i386")    ? 1
                                    : !strcmp(target, "arm")   ? 2
                                    : !strcmp(target, "arm64") ? 3
                                                               : 0)
                                 : (sizeof(void *) == 8 ? 0 : 1);
            rsrc = format_alloc("%s.rsrc.o", out);
            if (!write_icon_obj(rsrc, ic, nic, machine)) {
                fprintf(stderr, "conceptc: warning: cannot write %s\n", rsrc);
                rsrc = 0;
            }
        }
    }
    if (g_maxc) { /* each C file is compiled on its own (the compiler needs less memory), then the objects are linked */
        Buf objs = {0, 0, 0};
        int k;
        char *hpath = format_alloc("%s.h", g_pack.base);
        rc = 0;
        for (k = 1; k <= g_pack.ntu && !rc; k++) {
            char *o = format_alloc("%s.%d.o", g_pack.base, k);
            cmd = format_alloc("%s %s -fwrapv %s -c -o \"%s\" \"%s\"", cc, opt, cflags, o, g_pack.files[k - 1]);
            fprintf(stderr, "conceptc: [%d/%d] %s\n", k, g_pack.ntu, cmd);
            rc = system(cmd);
            buf_printf(&objs, " \"%s\"", o);
        }
        if (!rc) {
            char *rsp = 0; /* many objects: they go in a response file, because the command line has a length limit (Windows) */
            if (objs.n > 4000) {
                FILE *rf;
                rsp = format_alloc("%s.link", g_pack.base);
                rf = fopen(rsp, "wb");
                if (rf) {
                    fputs(objs.p, rf);
                    fclose(rf);
                    free(objs.p);
                    objs.p = format_alloc(" @\"%s\"", rsp);
                } else
                    rsp = 0;
            }
            cmd = format_alloc("%s %s -fwrapv %s%s -o \"%s\"%s%s%s%s%s%s", cc, opt, win ? "-static " : "", cflags, exe, objs.p, rsrc ? " \"" : "",
                       rsrc ? rsrc : "", rsrc ? "\"" : "", win ? "" : " -lm", (g_native_used && !win) ? " -ldl -lpthread" : "");
            fprintf(stderr, "conceptc: %s\n", cmd);
            rc = system(cmd);
            if (rsp)
                remove(rsp);
        }
        for (k = 1; k <= g_pack.ntu; k++) {
            char *o = format_alloc("%s.%d.o", g_pack.base, k);
            remove(o);
            if (!keep)
                remove(g_pack.files[k - 1]);
        }
        if (!keep)
            remove(hpath);
        if (rsrc)
            remove(rsrc);
        if (rc != 0) {
            fprintf(stderr, "conceptc: the C compiler failed (exit code %d)\n", rc);
            return 1;
        }
        return 0;
    }
    cmd = format_alloc("%s %s -fwrapv %s%s -o \"%s\" \"%s\"%s%s%s%s%s", cc, opt, win ? "-static " : "", cflags, exe, cpath, rsrc ? " \"" : "",
               rsrc ? rsrc : "", rsrc ? "\"" : "", win ? "" : " -lm", (g_native_used && !win) ? " -ldl -lpthread" : "");
    fprintf(stderr, "conceptc: %s\n", cmd);
    rc = system(cmd);
    if (!keep)
        remove(cpath);
    if (rsrc)
        remove(rsrc);
    if (rc != 0) {
        fprintf(stderr, "conceptc: the C compiler failed (exit code %d)\n", rc);
        return 1;
    }
    return 0;
}
