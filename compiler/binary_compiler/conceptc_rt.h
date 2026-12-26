/* conceptc runtime: values, strings, arrays, objects (reference counted).
   Portable C99: gcc, clang, mingw-w64, zig cc; amd64, i386, arm, arm64. */
#if defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <time.h>
#include <math.h>
#include <stdint.h>
#include <setjmp.h>
#include <stdarg.h>
#ifdef _WIN32
#include <windows.h>
#include <io.h>
#define RT_ISATTY(f) _isatty(_fileno(f))
#else
#include <sys/time.h>
#include <unistd.h>
#define RT_ISATTY(f) isatty(fileno(f))
#endif

typedef struct V { int t; union { double n; void *p; } u; } V;
enum { T_N = 0, T_S = 1, T_A = 2, T_O = 3, T_D = 4 };
/* gr: the room class of a string that += has grown in place (its block has str_cap(gr) bytes), 0 when the block is exact. It takes the
   padding on 64-bit systems and one byte on 32-bit ones. STR_INIT gives the fields of a string literal, before its text */
#if UINTPTR_MAX > 0xffffffffu
#define STR_HEAD int rc; unsigned int gr; size_t len;
#define STR_INIT(n) RC_IMMORTAL, 0, (n)
#else
#define STR_HEAD int rc; size_t len; unsigned char gr;
#define STR_INIT(n) RC_IMMORTAL, (n), 0
#endif
typedef struct Str { STR_HEAD char d[1]; } Str;
/* An array is either "numeric" (num = 1: only plain numbers without keys, stored as doubles in nv[], v and k unused) or "full"
   (num = 0: tagged values in v[] and optional keys in k[]). A numeric array becomes full (arr_full) the moment something else is stored
   in it, or anything needs v[] / k[]; it never goes back. Numeric arrays take 8 bytes per element instead of 16 + 8 and are much faster. */
/* hx: the index of the keys of a full array with many of them (see arr_find), NULL if there is none; hs: key searches made without it */
typedef struct Arr { int rc; int gx; long n, cap; V *v; Str **k; union { double *nv; struct KIdx *hx; }; short num; unsigned short hs; unsigned char *hb; } Arr;
/* hb: NULL for an array without holes (only a full array can have holes; reading never looks at it, so reads stay as fast as before). A hole is an element that was never set (a[5] = 6 on a shorter array leaves the elements before it empty):
   it reads as 0, but echo and the serializers skip it. hb[i] = 1 marks a hole; it has the capacity of the array. */
typedef V (*Fn)(V self, int argc, V *argv);
typedef struct Cls { const char *name; int nf; int *fmap; Fn *mtab; Fn *pget, *pset; int *pgs, *pss; Fn *ops; Fn fin; const char *anc; } Cls; /* pget/pset/pgs: properties by member id */
typedef struct Del { int rc; int gx; V self; Fn fn; } Del; /* a delegate: a method bound to an object */
typedef struct Obj { int rc; int gx; Cls *cls; V f[1]; } Obj;

/* GV: a variable of the program. In a program in several C files (--max-c-size) the variables are defined in the first file (CC_OWNER) and
   declared extern in the others; the functions of the runtime that are static are compiled in every file. */
#ifdef CC_MULTI
#ifdef CC_OWNER
#define GV(d, i) d i
#else
#define GV(d, i) extern d
#endif
#else
#define GV(d, i) static d i
#endif
GV(int g_argc, ); GV(char **g_argv, );
GV(int g_tty, ); /* stdout is a terminal: flush after every echo statement */
#define rt_flush() do { if (g_tty) fflush(stdout); } while (0)

static inline V mk(double d) { V v; v.t = T_N; v.u.n = d; return v; }
static inline V mkp(int t, void *p) { V v; v.t = t; v.u.p = p; return v; }
/* call stack of the running program (Class.method, file, current line), printed with a runtime error */
/* the error paths are cold: the compiler moves them out of the hot code (this matters for the inlined helpers on 32-bit targets) */
#if defined(__GNUC__)
#define CC_COLD __attribute__((cold, noinline))
#else
#define CC_COLD
#endif
typedef struct { const char *name, *file; int line; } Frame;
#ifdef CC_NO_TLS
#define TLS /* no workers: one thread, so the runtime state is plain static data (thread-local storage is slow on Windows, where gcc emulates it) */
#else
#define TLS __thread /* the runtime state of the running program is per thread (workers run in their own threads) */
#endif
GV(TLS Frame *g_stk, ); GV(TLS int g_sp, ); GV(TLS int g_cap, );
GV(TLS void (*g_worker_exit)(void), ); /* set in a worker thread: an uncaught error ends the worker only */
/* the frame stack is one fixed block (never moved), so a function can keep a pointer to its own frame */
#define RT_MAXFRAMES (1 << 20)
static void rt_grow(void) {
    if (g_cap) { fprintf(stderr, "Runtime error: stack overflow (too many nested calls)\n"); exit(1); }
    g_cap = RT_MAXFRAMES; g_stk = (Frame *)malloc((size_t)g_cap * sizeof(Frame));
    if (!g_stk) { fprintf(stderr, "Runtime error: out of memory\n"); exit(1); }
}
#define FENTER(n, f, l) do { if (g_sp >= g_cap) rt_grow(); g_stk[g_sp].name = (n); g_stk[g_sp].file = (f); g_stk[g_sp].line = (l); g_sp++; } while (0)
#define FLEAVE() (g_sp--)
#define FRDECL Frame *fr_ = &g_stk[g_sp - 1]
#define FLN(l) (fr_->line = (l))
#define FLNS(l) (g_stk[g_sp - 1].line = (l))
static CC_COLD void rt_trace(void) {
    int i, shown = 0;
    if (g_sp <= 0) return;
    fprintf(stderr, "Call stack:\n");
    for (i = g_sp - 1; i >= 0; i--) {
        if (shown == 40 && i > 5) { fprintf(stderr, "  ... %d more calls ...\n", i - 4); i = 5; shown++; continue; }
        fprintf(stderr, "  %s (%s:%d)\n", g_stk[i].name, g_stk[i].file, g_stk[i].line); shown++;
    }
}
/* exceptions: a stack of try handlers (setjmp); a runtime error inside a try is thrown as a string */
typedef struct TryF { jmp_buf jb; struct TryF *prev; int sp, rd; } TryF;
GV(TLS int g_rdepth, ); /* finalize() calls of released objects that are running (see rt_free) */
GV(TLS TryF *g_try, ); GV(TLS V g_exc, ); GV(TLS int g_inraise, ); GV(int g_fid_msg, = -1);
static CC_COLD void rt_raise(const char *m);
static CC_COLD void rt_err(const char *m) {
    if (g_try && !g_inraise) rt_raise(m);
    fflush(stdout); fprintf(stderr, "Runtime error: %s\n", m); rt_trace(); if (g_worker_exit) { fflush(stderr); g_worker_exit(); } exit(1);
}
static CC_COLD void rt_errf(const char *fmt, ...) {
    char b[1024]; va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap); rt_err(b);
}
/* a run-time error that the program survives, as in the interpreter: the error is printed (with the place where it happened) and the
   execution goes on, the operation giving 0. Unlike rt_err it is never thrown as an exception: try / catch does not see it, as in the interpreter. rt_err itself is for the errors that
   cannot be survived (out of memory, stack overflow, uncaught exceptions...). */
static CC_COLD void rt_soft(const char *m) {
    fflush(stdout);
    fprintf(stderr, "Runtime error: %s\n", m); rt_trace();
    fflush(stderr);
}
static CC_COLD void rt_softf(const char *fmt, ...) {
    char b[1024]; va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap); rt_soft(b);
}
/* typed parameters: kinds 0 number, 1 string, 2 array, 3 delegate, 4 object, 5 class (cn); null (0) is accepted for every kind but number */
static int rt_chkp(V v, int kind, const char *cn, const char *fn, int idx, const char *pn) {
    static const char *tn[] = { "number", "string", "array", "delegate", "object" };
    int ok;
    switch (kind) {
    case 0: ok = v.t == T_N; break;
    case 1: ok = v.t == T_S; break;
    case 2: ok = v.t == T_A; break;
    case 3: ok = v.t == T_D; break;
    case 4: ok = v.t == T_O; break;
    default:
        if (v.t == T_O) { Obj *o = (Obj *)v.u.p; char k[200]; snprintf(k, sizeof k, "|%s|", cn); ok = o->cls->anc ? strstr(o->cls->anc, k) != 0 : !strcmp(o->cls->name, cn); }
        else ok = 0;
    }
    if (!ok && kind != 0 && v.t == T_N && v.u.n == 0) ok = 1;
    if (!ok) {
        char given[160];
        if (v.t == T_O) snprintf(given, sizeof given, "object of class %s", ((Obj *)v.u.p)->cls->name); else snprintf(given, sizeof given, "%s", tn[v.t > 4 ? 4 : v.t]);
        rt_softf("%s: parameter %d (%s) must be %s, but %s is given", fn, idx, pn, kind == 5 ? cn : tn[kind], given);
    }
    return ok;
}
/* keeps a local variable in memory, so that its value is right after a longjmp */
static inline void rt_pin(V *p) {
#if defined(__GNUC__)
    __asm__ __volatile__("" : : "r"(p) : "memory");
#else
    (void)p;
#endif
}
static void rt_free(V v);
/* string literals are static and immortal: their count is RC_IMMORTAL and is never changed, so they can never be freed */
#define RC_IMMORTAL (1 << 28)
static inline V inc(V v) { if (v.t && *(int *)v.u.p < RC_IMMORTAL) ++*(int *)v.u.p; return v; }
static inline void dec(V v) { if (v.t && *(int *)v.u.p < RC_IMMORTAL && --*(int *)v.u.p == 0) rt_free(v); }
#define VS(s) mkp(T_S, (s))

static Str *str_new(const char *s, size_t n) {
    Str *r = (Str *)malloc(offsetof(Str, d) + n + 1);
    if (!r) rt_err("out of memory");
    r->rc = 1; r->gr = 0; r->len = n;
    if (s) memcpy(r->d, s, n);
    r->d[n] = 0;
    return r;
}
/* ---- numbers to text exactly as the interpreter writes them: its dtoa_milo (Milo Yip's Grisu2, the shortest text that reads back
   as the same number, laid out like JavaScript: 0.1, 1e21, 1.5e-7, 123456789012345680) ported to C ---- */
typedef struct { uint64_t f; int e; } DiyFp;
#define DP_SIGNIFICAND_SIZE 52
#define DP_EXPONENT_BIAS (0x3FF + DP_SIGNIFICAND_SIZE)
#define DP_HIDDEN_BIT ((uint64_t)1 << 52)
static DiyFp diy(uint64_t f, int e) { DiyFp r; r.f = f; r.e = e; return r; }
static DiyFp diy_from_double(double d) {
    union { double d; uint64_t u; } u; int be; uint64_t sig;
    u.d = d; be = (int)((u.u & ((uint64_t)0x7FF << 52)) >> 52); sig = u.u & (DP_HIDDEN_BIT - 1);
    return be ? diy(sig + DP_HIDDEN_BIT, be - DP_EXPONENT_BIAS) : diy(sig, -DP_EXPONENT_BIAS + 1);
}
static DiyFp diy_sub(DiyFp a, DiyFp b) { return (a.e != b.e || a.f < b.f) ? diy(0, 0) : diy(a.f - b.f, a.e); }
static DiyFp diy_mul(DiyFp x, DiyFp y) {
    const uint64_t M32 = 0xFFFFFFFFu;
    uint64_t a = x.f >> 32, b = x.f & M32, c = y.f >> 32, d = y.f & M32;
    uint64_t ac = a * c, bc = b * c, ad = a * d, bd = b * d;
    uint64_t tmp = (bd >> 32) + (ad & M32) + (bc & M32);
    tmp += 1U << 31;
    return diy(ac + (ad >> 32) + (bc >> 32) + (tmp >> 32), x.e + y.e + 64);
}
static DiyFp diy_normalize(DiyFp r) {
    while (!(r.f & DP_HIDDEN_BIT)) { r.f <<= 1; r.e--; }
    r.f <<= 64 - DP_SIGNIFICAND_SIZE - 1; r.e -= 64 - DP_SIGNIFICAND_SIZE - 1;
    return r;
}
static DiyFp diy_normalize_boundary(DiyFp r) {
    while (!(r.f & (DP_HIDDEN_BIT << 1))) { r.f <<= 1; r.e--; }
    r.f <<= 64 - DP_SIGNIFICAND_SIZE - 2; r.e -= 64 - DP_SIGNIFICAND_SIZE - 2;
    return r;
}
static DiyFp diy_cached_power(int e, int *K) {
    static const uint64_t F[] = {
        0xfa8fd5a0081c0288ull, 0xbaaee17fa23ebf76ull, 0x8b16fb203055ac76ull, 0xcf42894a5dce35eaull, 0x9a6bb0aa55653b2dull,
        0xe61acf033d1a45dfull, 0xab70fe17c79ac6caull, 0xff77b1fcbebcdc4full, 0xbe5691ef416bd60cull, 0x8dd01fad907ffc3cull,
        0xd3515c2831559a83ull, 0x9d71ac8fada6c9b5ull, 0xea9c227723ee8bcbull, 0xaecc49914078536dull, 0x823c12795db6ce57ull,
        0xc21094364dfb5637ull, 0x9096ea6f3848984full, 0xd77485cb25823ac7ull, 0xa086cfcd97bf97f4ull, 0xef340a98172aace5ull,
        0xb23867fb2a35b28eull, 0x84c8d4dfd2c63f3bull, 0xc5dd44271ad3cdbaull, 0x936b9fcebb25c996ull, 0xdbac6c247d62a584ull,
        0xa3ab66580d5fdaf6ull, 0xf3e2f893dec3f126ull, 0xb5b5ada8aaff80b8ull, 0x87625f056c7c4a8bull, 0xc9bcff6034c13053ull,
        0x964e858c91ba2655ull, 0xdff9772470297ebdull, 0xa6dfbd9fb8e5b88full, 0xf8a95fcf88747d94ull, 0xb94470938fa89bcfull,
        0x8a08f0f8bf0f156bull, 0xcdb02555653131b6ull, 0x993fe2c6d07b7facull, 0xe45c10c42a2b3b06ull, 0xaa242499697392d3ull,
        0xfd87b5f28300ca0eull, 0xbce5086492111aebull, 0x8cbccc096f5088ccull, 0xd1b71758e219652cull, 0x9c40000000000000ull,
        0xe8d4a51000000000ull, 0xad78ebc5ac620000ull, 0x813f3978f8940984ull, 0xc097ce7bc90715b3ull, 0x8f7e32ce7bea5c70ull,
        0xd5d238a4abe98068ull, 0x9f4f2726179a2245ull, 0xed63a231d4c4fb27ull, 0xb0de65388cc8ada8ull, 0x83c7088e1aab65dbull,
        0xc45d1df942711d9aull, 0x924d692ca61be758ull, 0xda01ee641a708deaull, 0xa26da3999aef774aull, 0xf209787bb47d6b85ull,
        0xb454e4a179dd1877ull, 0x865b86925b9bc5c2ull, 0xc83553c5c8965d3dull, 0x952ab45cfa97a0b3ull, 0xde469fbd99a05fe3ull,
        0xa59bc234db398c25ull, 0xf6c69a72a3989f5cull, 0xb7dcbf5354e9beceull, 0x88fcf317f22241e2ull, 0xcc20ce9bd35c78a5ull,
        0x98165af37b2153dfull, 0xe2a0b5dc971f303aull, 0xa8d9d1535ce3b396ull, 0xfb9b7cd9a4a7443cull, 0xbb764c4ca7a44410ull,
        0x8bab8eefb6409c1aull, 0xd01fef10a657842cull, 0x9b10a4e5e9913129ull, 0xe7109bfba19c0c9dull, 0xac2820d9623bf429ull,
        0x80444b5e7aa7cf85ull, 0xbf21e44003acdd2dull, 0x8e679c2f5e44ff8full, 0xd433179d9c8cb841ull, 0x9e19db92b4e31ba9ull,
        0xeb96bf6ebadf77d9ull, 0xaf87023b9bf0ee6bull };
    static const short E[] = {
        -1220, -1193, -1166, -1140, -1113, -1087, -1060, -1034, -1007, -980, -954, -927, -901, -874, -847, -821, -794, -768, -741,
        -715, -688, -661, -635, -608, -582, -555, -529, -502, -475, -449, -422, -396, -369, -343, -316, -289, -263, -236, -210, -183,
        -157, -130, -103, -77, -50, -24, 3, 30, 56, 83, 109, 136, 162, 189, 216, 242, 269, 295, 322, 348, 375, 402, 428, 455, 481,
        508, 534, 561, 588, 614, 641, 667, 694, 720, 747, 774, 800, 827, 853, 880, 907, 933, 960, 986, 1013, 1039, 1066 };
    double dk = (-61 - e) * 0.30102999566398114 + 347;
    int k = (int)dk; unsigned idx;
    if (k != dk) k++;
    idx = (unsigned)((k >> 3) + 1);
    *K = -(-348 + (int)(idx << 3));
    if (idx >= sizeof F / sizeof F[0]) return diy(0, 0);
    return diy(F[idx], E[idx]);
}
static void grisu_round(char *b, int len, uint64_t delta, uint64_t rest, uint64_t ten_kappa, uint64_t wp_w) {
    while (rest < wp_w && delta - rest >= ten_kappa && (rest + ten_kappa < wp_w || wp_w - rest > rest + ten_kappa - wp_w)) {
        b[len - 1]--; rest += ten_kappa;
    }
}
static void grisu_digits(DiyFp W, DiyFp Mp, uint64_t delta, char *b, int *len, int *K) {
    static const uint32_t P10[] = { 1, 10, 100, 1000, 10000, 100000, 1000000, 10000000, 100000000, 1000000000 };
    DiyFp one = diy((uint64_t)1 << -Mp.e, Mp.e), wp_w = diy_sub(Mp, W);
    uint32_t p1 = (uint32_t)(Mp.f >> -one.e);
    uint64_t p2 = Mp.f & (one.f - 1);
    int kappa = p1 < 10 ? 1 : p1 < 100 ? 2 : p1 < 1000 ? 3 : p1 < 10000 ? 4 : p1 < 100000 ? 5 : p1 < 1000000 ? 6 : p1 < 10000000 ? 7 : p1 < 100000000 ? 8 : p1 < 1000000000 ? 9 : 10;
    *len = 0;
    while (kappa > 0) {
        uint32_t d = p1 / P10[kappa - 1]; uint64_t tmp;
        p1 %= P10[kappa - 1];
        if (d || *len) b[(*len)++] = (char)('0' + d);
        kappa--;
        tmp = ((uint64_t)p1 << -one.e) + p2;
        if (tmp <= delta) { *K += kappa; grisu_round(b, *len, delta, tmp, (uint64_t)P10[kappa] << -one.e, wp_w.f); return; }
    }
    for (;;) {
        char d;
        p2 *= 10; delta *= 10;
        d = (char)(p2 >> -one.e);
        if (d || *len) b[(*len)++] = (char)('0' + d);
        p2 &= one.f - 1;
        kappa--;
        if (p2 < delta) { *K += kappa; grisu_round(b, *len, delta, p2, one.f, (-kappa > 9 ? 0 : wp_w.f * P10[-kappa])); return; } /* beyond the table the original reads memory past it (zeros in practice): same result, no overflow */
    }
}
static void grisu_exponent(int K, char *b) {
    if (K < 0) { *b++ = '-'; K = -K; }
    if (K >= 100) { *b++ = (char)('0' + K / 100); K %= 100; *b++ = (char)('0' + K / 10); *b++ = (char)('0' + K % 10); }
    else if (K >= 10) { *b++ = (char)('0' + K / 10); *b++ = (char)('0' + K % 10); }
    else *b++ = (char)('0' + K);
    *b = 0;
}
static void grisu_prettify(char *b, int length, int k) {
    int kk = length + k, i;
    if (length <= kk && kk <= 21) { for (i = length; i < kk; i++) b[i] = '0'; b[kk] = 0; }
    else if (0 < kk && kk <= 21) { memmove(&b[kk + 1], &b[kk], (size_t)(length - kk)); b[kk] = '.'; b[length + 1] = 0; }
    else if (-6 < kk && kk <= 0) {
        int offset = 2 - kk;
        memmove(&b[offset], &b[0], (size_t)length); b[0] = '0'; b[1] = '.';
        for (i = 2; i < offset; i++) b[i] = '0';
        b[length + offset] = 0;
    } else if (length == 1) { b[1] = 'e'; grisu_exponent(kk - 1, &b[2]); }
    else { memmove(&b[2], &b[1], (size_t)(length - 1)); b[1] = '.'; b[length + 1] = 'e'; grisu_exponent(kk - 1, &b[length + 2]); }
}
/* b must hold at least 32 bytes; returns the length */
static int fmt_num(char *b, double d) {
    char *o = b;
    if (d != d) { strcpy(b, "NaN"); return 3; }
    if (d == HUGE_VAL) { strcpy(b, "inf"); return 3; }
    if (d == -HUGE_VAL) { strcpy(b, "-inf"); return 4; }
    if (d == 0) { b[0] = '0'; b[1] = 0; return 1; }
    if (d < 0) { *o++ = '-'; d = -d; }
    {
        DiyFp v = diy_from_double(d), mi, pl, cmk, W, Wp, Wm; int length, K;
        pl = diy_normalize_boundary(diy((v.f << 1) + 1, v.e - 1));
        mi = v.f == DP_HIDDEN_BIT ? diy((v.f << 2) - 1, v.e - 2) : diy((v.f << 1) - 1, v.e - 1);
        mi.f <<= mi.e - pl.e; mi.e = pl.e;
        cmk = diy_cached_power(pl.e, &K);
        W = diy_mul(diy_normalize(v), cmk); Wp = diy_mul(pl, cmk); Wm = diy_mul(mi, cmk);
        Wm.f++; Wp.f--;
        grisu_digits(W, Wp, Wp.f - Wm.f, o, &length, &K);
        grisu_prettify(o, length, K);
    }
    return (int)strlen(b);
}
static double str_num(V s) { return strtod(((Str *)s.u.p)->d, NULL); }
static inline int truthy(V v) {
    switch (v.t) {
    case T_N: return v.u.n != 0;
    case T_S: return ((Str *)v.u.p)->len > 0;
    case T_A: return ((Arr *)v.u.p)->n > 0;
    default: return 1;
    }
}
/* ---- operator overloading: Cls.ops[op] is the operator method of a class (NULL when it has none) ---- */
enum { OV_ASG, OV_ASU, OV_ADI, OV_AMU, OV_ADV, OV_ARE, OV_AAN, OV_AXO, OV_AOR, OV_ASL, OV_ASR, OV_IDX, OV_NOT, OV_COM, OV_INC, OV_DEC,
       OV_SUM, OV_DIF, OV_MUL, OV_DIV, OV_REM, OV_SHL, OV_SHR, OV_LES, OV_LEQ, OV_GRE, OV_GEQ, OV_EQU, OV_NEQ, OV_AND, OV_XOR, OV_OR, OV_BAN, OV_BOR, OV_N };
static const char *OV_SYM[] = { "=", "+=", "-=", "*=", "/=", "%=", "&=", "^=", "|=", "<<=", ">>=", "[]", "!", "~", "++", "--",
       "+", "-", "*", "/", "%", "<<", ">>", "<", "<=", ">", ">=", "==", "!=", "&", "^", "|", "&&", "||" };
static inline int ov_has(V o, int op) { return o.t == T_O && ((Obj *)o.u.p)->cls->ops && ((Obj *)o.u.p)->cls->ops[op]; }
/* where the caller of an operator wants the new value of its operand, when the operator takes it by reference (a var parameter) and
   changes it. Set just before the operator is called, used only by that call. */
GV(TLS V *g_ovw, );
/* a and b are borrowed; the result is owned */
static V ov_bin(int op, V a, V b) {
    V ar[2], r, *w = g_ovw; Fn f;
    g_ovw = NULL;
    if (!ov_has(a, op)) { rt_softf("operator %s is not defined for class %s", OV_SYM[op], a.t == T_O ? ((Obj *)a.u.p)->cls->name : "?"); return mk(0); }
    f = ((Obj *)a.u.p)->cls->ops[op];
    ar[0] = inc(b); ar[1] = mk(0.0);
    inc(a); r = f(a, 1, ar); dec(a);
    if (ar[1].t & 1) { if (w) { if (w->t >= 0) dec(*w); *w = ar[0]; } else dec(ar[0]); }
    return r;
}
static V ov_un(int op, V a) {
    V ar[2], r; Fn f;
    if (!ov_has(a, op)) { rt_softf("operator %s is not defined for class %s", OV_SYM[op], a.t == T_O ? ((Obj *)a.u.p)->cls->name : "?"); return mk(0); }
    f = ((Obj *)a.u.p)->cls->ops[op];
    ar[0] = mk(0.0); ar[1] = mk(0.0);
    inc(a); r = f(a, 0, ar); dec(a);
    return r;
}
static int ov_bool(int op, V a, V b) { V r = ov_bin(op, a, b); int t = truthy(r); dec(r); return t; }
/* obj[i] = v through operator []: the runtime sets g_want_ref before calling the operator; the operator copies it (want_ref_) and,
   when it returns a member or an array element, records that place here, so that the value is stored there */
typedef struct { int kind; V owner, idx; int fid, dyn; } RefReq; /* kind: 0 none, 1 member fid of owner, 2 element idx of owner */
GV(TLS int g_want_ref, ); GV(TLS RefReq g_ref, );
static void rt_ref_clear(void) { if (g_ref.kind) { dec(g_ref.owner); if (g_ref.kind == 2) dec(g_ref.idx); } g_ref.kind = 0; }
static void rt_ref_mem(V owner, int fid, int dyn) { rt_ref_clear(); g_ref.kind = 1; g_ref.owner = inc(owner); g_ref.fid = fid; g_ref.dyn = dyn; }
static void rt_ref_idx(V owner, V idx) { rt_ref_clear(); g_ref.kind = 2; g_ref.owner = inc(owner); g_ref.idx = inc(idx); }


/* ---- arrays ---- */
/* ---- cycle collector: every array, object and delegate is registered; gx = index << 1 | 1 once its finalizer has run ---- */
/* the registry holds one machine word per container: the pointer with its type (T_A, T_O or T_D) in the low 3 bits (every container is
   8-byte aligned). This is a third of the memory of a table of values on 32-bit systems. */
typedef uintptr_t GcRef;
static inline GcRef gcr_of(V v) { return (uintptr_t)v.u.p | (uintptr_t)v.t; }
static inline V gcr_val(GcRef r) { V v; v.t = (int)(r & 7); v.u.p = (void *)(r & ~(uintptr_t)7); return v; }
GV(TLS GcRef *g_gcv, ); GV(TLS long g_gcn, ); GV(TLS long g_gccap, ); GV(TLS long g_gcnext, = 1000);
/* ---- small-block pool for objects and arrays: free lists by size (multiples of 8 bytes), cut from 64 KB blocks.
   Much faster than malloc/free (on Windows especially) for programs that create and drop millions of objects. ---- */
#define POOL_MAX 512
GV(TLS void *g_pool[POOL_MAX / 8 + 1], );
/* the pool hides freed memory from AddressSanitizer: it is off under ASan, or with -DCC_NO_POOL */
#if !defined(CC_NO_POOL) && defined(__SANITIZE_ADDRESS__)
#define CC_NO_POOL 1
#endif
#if !defined(CC_NO_POOL) && defined(__has_feature)
#if __has_feature(address_sanitizer)
#define CC_NO_POOL 1
#endif
#endif
static void *pool_alloc(size_t n) {
    size_t k; void *p;
#ifdef CC_NO_POOL
    return malloc(n);
#endif
    if (n > POOL_MAX) return malloc(n);
    k = (n + 7) >> 3; p = g_pool[k];
    if (p) { g_pool[k] = *(void **)p; return p; }
    { size_t sz = k << 3, cnt = 65536 / sz, i; char *b = (char *)malloc(sz * cnt); if (!b) return NULL;
      for (i = 1; i < cnt; i++) { *(void **)(b + i * sz) = g_pool[k]; g_pool[k] = b + i * sz; }
      return b; }
}
static void pool_free(void *p, size_t n) {
    size_t k;
#ifdef CC_NO_POOL
    free(p); return;
#endif
    if (n > POOL_MAX) { free(p); return; }
    k = (n + 7) >> 3; *(void **)p = g_pool[k]; g_pool[k] = p;
}

static inline void gc_reg(V v) {
    if (g_gcn == g_gccap) { g_gccap = g_gccap ? g_gccap * 2 : 1024; g_gcv = (GcRef *)realloc(g_gcv, (size_t)g_gccap * sizeof(GcRef)); if (!g_gcv) rt_err("out of memory"); }
    ((int *)v.u.p)[1] = (int)(g_gcn << 1); g_gcv[g_gcn++] = gcr_of(v);
}
static inline void gc_unreg(V v) {
    long i = ((int *)v.u.p)[1] >> 1;
    if (i < g_gcn && g_gcv[i] == gcr_of(v)) { V last = gcr_val(g_gcv[--g_gcn]); g_gcv[i] = gcr_of(last); ((int *)last.u.p)[1] = (int)((i << 1) | (((int *)last.u.p)[1] & 1)); }
}
static Arr *arr_new(void) { Arr *a = (Arr *)pool_alloc(sizeof(Arr)); if (!a) rt_err("out of memory"); memset(a, 0, sizeof(Arr)); a->rc = 1; a->num = 1; gc_reg(mkp(T_A, a)); return a; }
/* a numeric array becomes a full one: the numbers are copied to tagged values */
static void arr_full(Arr *a) {
    long i, cap;
    if (!a->num) return;
    cap = a->cap ? a->cap : 4;
    a->v = (V *)malloc((size_t)cap * sizeof(V)); a->k = (Str **)calloc((size_t)cap, sizeof(Str *));
    if (!a->v || !a->k) rt_err("out of memory");
    for (i = 0; i < a->n; i++) a->v[i] = mk(a->nv[i]);
    free(a->nv); a->nv = NULL; a->cap = cap; a->num = 0;
}
/* element i (borrowed; not counted), whatever the representation; i must be in range */
static inline V arr_at(Arr *a, long i) { return a->num ? mk(a->nv[i]) : a->v[i]; }
static inline Str *arr_key(Arr *a, long i) { return a->num ? NULL : a->k[i]; }
/* the hole flags follow the capacity of the array (the new part is cleared) */
static void arr_hgrow(Arr *a) {
    if (!a->hb) return;
    a->hb = (unsigned char *)realloc(a->hb, (size_t)a->cap);
    if (!a->hb) rt_err("out of memory");
    memset(a->hb + a->n, 0, (size_t)(a->cap - a->n));
}
static inline int arr_hole(Arr *a, long i) { return a->hb && a->hb[i]; }
static void arr_push(Arr *a, V v, Str *k) {
    if (a->num) {
        if (!k && v.t == T_N) {
            if (a->n == a->cap) {
                a->cap = a->cap ? a->cap * 2 : 8;
                a->nv = (double *)realloc(a->nv, (size_t)a->cap * sizeof(double));
                if (!a->nv) rt_err("out of memory");
                arr_hgrow(a);
            }
            a->nv[a->n++] = v.u.n;
            return;
        }
        arr_full(a);
    }
    if (a->n == a->cap) {
        a->cap = a->cap ? a->cap * 2 : 4;
        a->v = (V *)realloc(a->v, a->cap * sizeof(V));
        a->k = (Str **)realloc(a->k, a->cap * sizeof(Str *));
        if (!a->v || !a->k) rt_err("out of memory");
        arr_hgrow(a);
    }
    a->v[a->n] = v;
    if (k && k->rc < RC_IMMORTAL) k->rc++;
    a->k[a->n] = k;
    a->n++;
}
/* appends an element that is not set (the gap that a[i] = v leaves) */
static void arr_push_hole(Arr *a) {
    arr_full(a); /* an array with holes is always a full one: the fast paths for numeric arrays do not look at the flags */
    arr_push(a, mk(0), NULL);
    if (!a->hb) { a->hb = (unsigned char *)calloc((size_t)a->cap, 1); if (!a->hb) rt_err("out of memory"); }
    a->hb[a->n - 1] = 1;
}
/* The index of the keys: an open hash table with the positions of the elements (+ 1, 0 = free). It covers the first n elements of the
   array; the ones added later get in at the next search. It is made only for an array with at least KIDX_MIN elements that is searched
   repeatedly, and it is dropped when elements move. Without memory for it, the search is just linear. */
#define KIDX_MIN 16
#define KIDX_WAIT 8
typedef struct KIdx { long n; size_t used, mask; int s[1]; } KIdx;
static size_t key_hash(Str *k) {
    unsigned int h = 2166136261u; size_t i;
    for (i = 0; i < k->len; i++) h = (h ^ (unsigned char)k->d[i]) * 16777619u;
    return h ^ (h >> 15);
}
static inline int key_eq(Str *a, Str *b) { return a == b || (a->len == b->len && !memcmp(a->d, b->d, b->len)); }
static void arr_noindex(Arr *a) { if (!a->num) { free(a->hx); a->hx = NULL; a->hs = 0; } }
/* brings the index up to date; 0: there is no memory for it */
static int arr_index(Arr *a) {
    KIdx *x = a->hx; size_t h;
    while (!x || x->n < a->n) {
        if (!x || (x->used + 1) * 4 > (x->mask + 1) * 3) { /* a new table, twice as big: filled from the start */
            size_t c = x ? (x->mask + 1) * 2 : 32;
            free(x); a->hx = NULL;
            if (a->n >= 0x7ffffff0L || !(x = (KIdx *)calloc(1, offsetof(KIdx, s) + c * sizeof(int)))) return 0;
            x->mask = c - 1; a->hx = x;
        }
        while (x->n < a->n && (x->used + 1) * 4 <= (x->mask + 1) * 3) {
            Str *k = a->k[x->n];
            if (k) {
                for (h = key_hash(k) & x->mask; x->s[h] && !key_eq(a->k[x->s[h] - 1], k); h = (h + 1) & x->mask) ;
                if (!x->s[h]) { x->s[h] = (int)x->n + 1; x->used++; } /* of equal keys, the first one is found */
            }
            x->n++;
        }
    }
    return 1;
}
static long arr_find(Arr *a, Str *k) {
    long i;
    if (a->num) return -1; /* no keys */
    if (a->n >= KIDX_MIN && (a->hx || ++a->hs > KIDX_WAIT)) {
        if (arr_index(a)) {
            KIdx *x = a->hx; size_t h;
            for (h = key_hash(k) & x->mask; x->s[h]; h = (h + 1) & x->mask)
                if (key_eq(a->k[x->s[h] - 1], k)) return x->s[h] - 1;
            return -1;
        }
        a->hs = 0;
    }
    for (i = 0; i < a->n; i++)
        if (a->k[i] && key_eq(a->k[i], k)) return i;
    return -1;
}
static V arr_lit(void) { return mkp(T_A, arr_new()); }
static void arr_add(V a, V v) { arr_push((Arr *)a.u.p, v, NULL); }
static void arr_set(V o, V i, V val);
static void arr_addk(V a, V key, V v) {
    if (key.t == T_S) {
        Arr *r = (Arr *)a.u.p; long i = arr_find(r, (Str *)key.u.p);
        if (i >= 0) { dec(r->v[i]); r->v[i] = v; if (r->hb) r->hb[i] = 0; } else arr_push(r, v, (Str *)key.u.p);
    } else if (key.t == T_N) { arr_set(a, key, v); /* numeric key: same as a[key] = v */
    } else arr_push((Arr *)a.u.p, v, NULL);
}
static V op_index_slow(V o, V i);
static inline V op_index(V o, V i) {
    if (o.t == T_A && i.t == T_N) {
        Arr *a = (Arr *)o.u.p; long x = (long)i.u.n;
        if (x >= 0 && x < a->n) return a->num ? mk(a->nv[x]) : inc(a->v[x]);
    }
    return op_index_slow(o, i);
}
static inline V op_indexi(V o, long long i) {
    if (o.t == T_A) { Arr *a = (Arr *)o.u.p; if ((unsigned long long)i < (unsigned long long)a->n) return a->num ? mk(a->nv[i]) : inc(a->v[i]); }
    return op_index_slow(o, mk((double)i));
}
static inline int arr_truthi(V o, long long i) {
    V t; int r;
    if (o.t == T_A) { Arr *a = (Arr *)o.u.p; if ((unsigned long long)i < (unsigned long long)a->n) return a->num ? a->nv[i] != 0 : truthy(a->v[i]); }
    t = op_index_slow(o, mk((double)i)); r = truthy(t); dec(t); return r;
}
/* o[i] = number, when o is an array and either i is inside it and the old element is a plain number (so no operator= and nothing to
   release), or the array is numeric and i is the next element (appending) */
static inline int arr_setn(V o, long long i, V val) {
    if (o.t == T_A) {
        Arr *a = (Arr *)o.u.p;
        if ((unsigned long long)i < (unsigned long long)a->n) {
            if (a->num) { a->nv[i] = val.u.n; return 1; }
            if (!a->hb && a->v[i].t == T_N) { a->v[i].u.n = val.u.n; return 1; } /* an array with holes: the slow path clears the flag */
        } else if (a->num && i == (long long)a->n) { arr_push(a, val, NULL); return 1; }
    }
    return 0;
}
static V op_index_slow(V o, V i) {
    if (o.t == T_A) {
        Arr *a = (Arr *)o.u.p;
        if (i.t == T_N) {
            long x = (long)i.u.n;
            if (x < 0) { rt_soft("Invalid index in array expression (negative index ?)"); return mk(0); }
            return x >= a->n ? mk(0) : inc(arr_at(a, x));
        }
        if (i.t == T_S) { long x = arr_find(a, (Str *)i.u.p); return x < 0 ? mk(0) : inc(arr_at(a, x)); }
        rt_soft("invalid array index type"); return mk(0);
    }
    if (o.t == T_S && i.t == T_N) {
        Str *s = (Str *)o.u.p; long x = (long)i.u.n;
        if (x >= 0 && x < (long)s->len) return VS(str_new(s->d + x, 1));
        return VS(str_new("", 0));
    }
    if (o.t == T_O) return ov_bin(OV_IDX, o, i);
    rt_soft("indexing a value that is not an array or a string");
    return mk(0);
}
static void arr_set_slow(V o, V i, V val);
static void mset(V o, int fid, V val);
static void msetp(V o, int fid, V val);
static void arr_set(V o, V i, V val) { /* fast path: number index inside the array */
    if (o.t == T_A && i.t == T_N) {
        Arr *a = (Arr *)o.u.p; long x = (long)i.u.n;
        if (x >= 0 && x < a->n) {
            if (a->num) { if (val.t == T_N) { a->nv[x] = val.u.n; return; } arr_full(a); }
            if (!a->hb) { V old = a->v[x]; a->v[x] = val; dec(old); return; }
        }
    }
    arr_set_slow(o, i, val);
}
static void arr_set_slow(V o, V i, V val) { /* val is owned and moved in */
    Arr *a; long x;
    if (o.t == T_O && ov_has(o, OV_IDX)) { /* obj[i] = v: stored where operator [] says its result lives */
        RefReq r; V t;
        rt_ref_clear();
        g_want_ref = 1;
        t = ov_bin(OV_IDX, o, i);
        g_want_ref = 0;
        r = g_ref; g_ref.kind = 0;
        dec(t);
        if (r.kind == 1) { if (r.dyn) msetp(r.owner, r.fid, val); else mset(r.owner, r.fid, val); dec(r.owner); }
        else if (r.kind == 2) { arr_set(r.owner, r.idx, val); dec(r.owner); dec(r.idx); }
        else dec(val); /* operator [] returned a temporary value: the assignment is lost, as in the interpreter */
        return;
    }
    if (o.t != T_A) { rt_soft("assignment to an index of a value that is not an array"); dec(val); return; }
    a = (Arr *)o.u.p;
    if (a->num && !(i.t == T_N && val.t == T_N)) arr_full(a); /* something that is not a number: the array becomes a full one */
    if (i.t == T_N) {
        x = (long)i.u.n;
        if (x < 0) { rt_soft("Invalid index in array expression (negative index ?)"); dec(val); return; }
        while (a->n < x) arr_push_hole(a);
        if (x < a->n) { if (a->num) a->nv[x] = val.u.n; else { V old = a->v[x]; a->v[x] = val; dec(old); } if (a->hb) a->hb[x] = 0; } else arr_push(a, val, NULL);
    } else if (i.t == T_S) {
        x = arr_find(a, (Str *)i.u.p);
        if (x >= 0) { V old = a->v[x]; a->v[x] = val; dec(old); if (a->hb) a->hb[x] = 0; } else arr_push(a, val, (Str *)i.u.p);
    } else { rt_soft("invalid array index type"); dec(val); }
}
/* s[i] = val on a string: the character at i is replaced by the string val, which may be empty or longer than one
   character. Returns 0 when nothing changes: index outside of the string, or val is not a string (an error). */
static int str_setidx(V s, V i, V val, V *out) {
    Str *a = (Str *)s.u.p, *b; long x; size_t n; char *buf;
    if (val.t != T_S) { rt_soft("A string character must be replaced only by a string"); return 0; }
    if (i.t == T_N) x = (long)i.u.n; else if (i.t == T_S) x = (long)strtod(((Str *)i.u.p)->d, NULL); else return 0;
    if (x < 0 || (size_t)x >= (size_t)a->len) return 0;
    b = (Str *)val.u.p;
    n = (size_t)a->len - 1 + (size_t)b->len;
    buf = (char *)malloc(n + 1);
    if (!buf) rt_err("out of memory");
    memcpy(buf, a->d, (size_t)x);
    memcpy(buf + x, b->d, (size_t)b->len);
    memcpy(buf + x + b->len, a->d + x + 1, (size_t)a->len - (size_t)x - 1);
    *out = VS(str_new(buf, n));
    free(buf);
    return 1;
}
static void op_delete(V o, V i) {
    Arr *a; long x, j;
    if (o.t != T_A) return;
    a = (Arr *)o.u.p;
    if (i.t == T_N) x = (long)i.u.n; else if (i.t == T_S) x = arr_find(a, (Str *)i.u.p); else return;
    if (x < 0 || x >= a->n) return;
    if (a->hb) { for (j = x; j + 1 < a->n; j++) a->hb[j] = a->hb[j + 1]; a->hb[a->n - 1] = 0; }
    if (a->num) { for (j = x; j + 1 < a->n; j++) a->nv[j] = a->nv[j + 1]; a->n--; return; }
    arr_noindex(a);
    dec(a->v[x]);
    if (a->k[x] && a->k[x]->rc < RC_IMMORTAL && --a->k[x]->rc == 0) free(a->k[x]);
    for (j = x; j + 1 < a->n; j++) { a->v[j] = a->v[j + 1]; a->k[j] = a->k[j + 1]; }
    a->n--;
}
static V op_len(V a) {
    if (a.t == T_S) return mk((double)((Str *)a.u.p)->len);
    if (a.t == T_A) return mk((double)((Arr *)a.u.p)->n);
    return mk(0);
}
static V rt_clarg(void) {
    Arr *a = arr_new(); int i;
    for (i = 1; i < g_argc; i++) arr_push(a, VS(str_new(g_argv[i], strlen(g_argv[i]))), NULL);
    return mkp(T_A, a);
}

/* ---- releasing a value whose last reference is gone ----
   A container releases the values that it holds by recursion, up to RT_MAXNEST levels (the fast way); below that with an explicit stack,
   so that a long list or a deep tree cannot overflow the C stack. Both walk depth first, so the finalize() calls keep one order. Releases
   can also nest through a finalize() that drops references itself: beyond RT_MAXREL nested ones, the next object with a finalize() waits
   in a queue until the outermost one is done (it stays registered with a count of 0, so the cycle collector treats it as live). */
#define RT_MAXNEST 100
#define RT_MAXREL 200
GV(TLS V *g_relq, ); GV(TLS long g_relqn, ); GV(TLS long g_relqcap, );
/* an object with a finalize(). 0: it is not released now (finalize() stored it somewhere, or it is queued) */
static int rel_finalize(V v) {
    Obj *o = (Obj *)v.u.p; V a[1]; V r;
    if (g_rdepth >= RT_MAXREL) {
        if (g_relqn == g_relqcap) {
            long cap = g_relqcap ? g_relqcap * 2 : 64; V *q = (V *)realloc(g_relq, (size_t)cap * sizeof(V));
            if (q) { g_relq = q; g_relqcap = cap; }
        }
        if (g_relqn < g_relqcap) { g_relq[g_relqn++] = v; return 0; }
    }
    o->rc = 1; g_rdepth++; r = o->cls->fin(v, 0, a); dec(r); g_rdepth--; /* the destructor runs while the object is still alive */
    return --o->rc <= 0; /* else it stored itself somewhere: it lives on */
}
/* what happens to a container before its values are released; 0: nothing more to do */
static inline int rel_begin(V v) {
    if (v.t == T_O) { Obj *o = (Obj *)v.u.p; if (o->cls->fin && !(o->gx & 1) && !rel_finalize(v)) return 0; }
    gc_unreg(v);
    return 1;
}
/* drops one reference held by a container that is being released: a container that loses its last one is returned in *c */
static inline void rel_drop(V x, V *c) {
    if (x.t && *(int *)x.u.p < RC_IMMORTAL && --*(int *)x.u.p == 0) { if (x.t == T_S) free(x.u.p); else *c = x; }
}
typedef struct { V v; long i; } RelF; /* a container and the position of the next value to release */
/* releases the container v and all that only it holds, without recursion */
#if defined(__GNUC__)
__attribute__((noinline))
#endif
static void rel_deep(V v) {
    RelF local[16], *st = local; long n = 0, cap = 16, i = 0;
    if (!rel_begin(v)) return;
    for (;;) {
        V c = mk(0); /* stays a number until a container has to be released first */
        if (v.t == T_A) {
            Arr *a = (Arr *)v.u.p;
            if (!a->num) while (i < a->n && !c.t) {
                Str *k = a->k[i];
                if (k && k->rc < RC_IMMORTAL && --k->rc == 0) free(k);
                rel_drop(a->v[i++], &c);
            }
            if (!c.t) {
                free(a->hb);
                if (a->num) free(a->nv); else { free(a->v); free(a->k); free(a->hx); }
                pool_free(a, sizeof(Arr));
            }
        } else if (v.t == T_O) {
            Obj *o = (Obj *)v.u.p;
            while (i < o->cls->nf && !c.t) rel_drop(o->f[i++], &c);
            if (!c.t) pool_free(o, offsetof(Obj, f) + (size_t)o->cls->nf * sizeof(V));
        } else {
            Del *d = (Del *)v.u.p;
            if (!i) { i = 1; rel_drop(d->self, &c); }
            if (!c.t) free(d);
        }
        if (c.t) { /* release c, then go on with v */
            if (n == cap) {
                RelF *g = (RelF *)malloc((size_t)cap * 2 * sizeof(RelF));
                if (!g) { rel_deep(c); continue; }
                memcpy(g, st, (size_t)n * sizeof(RelF));
                if (st != local) free(st);
                st = g; cap *= 2;
            }
            if (rel_begin(c)) { st[n].v = v; st[n].i = i; n++; v = c; i = 0; }
            continue;
        }
        if (!n) break;
        n--; v = st[n].v; i = st[n].i;
    }
    if (st != local) free(st);
}
static void rel_rec(V v, int nest);
static inline void rel_dec(V v, int nest) {
    if (v.t && *(int *)v.u.p < RC_IMMORTAL && --*(int *)v.u.p == 0) {
        if (v.t == T_S) free(v.u.p); else if (nest < RT_MAXNEST) rel_rec(v, nest + 1); else rel_deep(v);
    }
}
static void rel_rec(V v, int nest) {
    switch (v.t) {
    case T_A: {
        Arr *a = (Arr *)v.u.p; long i;
        gc_unreg(v);
        free(a->hb);
        if (a->num) { free(a->nv); pool_free(a, sizeof(Arr)); break; }
        for (i = 0; i < a->n; i++) { rel_dec(a->v[i], nest); if (a->k[i] && a->k[i]->rc < RC_IMMORTAL && --a->k[i]->rc == 0) free(a->k[i]); }
        free(a->v); free(a->k); free(a->hx); pool_free(a, sizeof(Arr)); break;
    }
    case T_O: {
        Obj *o = (Obj *)v.u.p; int i;
        if (o->cls->fin && !(o->gx & 1) && !rel_finalize(v)) break;
        gc_unreg(v);
        for (i = 0; i < o->cls->nf; i++) rel_dec(o->f[i], nest);
        pool_free(o, offsetof(Obj, f) + (size_t)o->cls->nf * sizeof(V)); break;
    }
    case T_D: { Del *d = (Del *)v.u.p; gc_unreg(v); rel_dec(d->self, nest); free(d); break; }
    }
}
#if defined(__GNUC__)
__attribute__((noinline)) /* else it is inlined in dec(), which then is not inlined itself */
#endif
static void rt_free(V v) {
    if (v.t == T_S) { if (((Str *)v.u.p)->rc < RC_IMMORTAL) free(v.u.p); return; }
    rel_rec(v, 0);
    if (g_relqn && !g_rdepth) {
        while (g_relqn) rel_deep(g_relq[--g_relqn]);
        free(g_relq); g_relq = NULL; g_relqcap = 0;
    }
}


/* children of a container (borrowed): calls f for each value that is itself a container */
#define GC_CHILDREN(val_, DO) do { \
    if ((val_).t == T_A) { Arr *a_ = (Arr *)(val_).u.p; long i_; if (!a_->num) for (i_ = 0; i_ < a_->n; i_++) { V c = a_->v[i_]; if (c.t == T_A || c.t == T_O || c.t == T_D) { DO; } } } \
    else if ((val_).t == T_O) { Obj *o_ = (Obj *)(val_).u.p; int i_; for (i_ = 0; i_ < o_->cls->nf; i_++) { V c = o_->f[i_]; if (c.t == T_A || c.t == T_O || c.t == T_D) { DO; } } } \
    else if ((val_).t == T_D) { V c = ((Del *)(val_).u.p)->self; if (c.t == T_A || c.t == T_O || c.t == T_D) { DO; } } } while (0)
static void gc_collect(void) {
    long n = g_gcn, i, ng = 0, sp = 0; int *stk, *cnt; char *live; GcRef *garb;
    if (n < 2) { g_gcnext = 1000; return; }
    cnt = (int *)malloc((size_t)n * sizeof(int)); live = (char *)calloc((size_t)n, 1); stk = (int *)malloc((size_t)n * sizeof(int));
    if (!cnt || !live || !stk) { free(cnt); free(live); free(stk); g_gcnext = 2 * n; return; }
    for (i = 0; i < n; i++) { int rc = *(int *)(g_gcv[i] & ~(uintptr_t)7); cnt[i] = rc <= 0 ? (1 << 30) : rc; }
    for (i = 0; i < n; i++) GC_CHILDREN(gcr_val(g_gcv[i]), { long ci = ((int *)c.u.p)[1] >> 1; cnt[ci]--; });
    for (i = 0; i < n; i++) if (cnt[i] > 0 && !live[i]) {
        live[i] = 1; stk[sp++] = (int)i;
        while (sp) { long k = stk[--sp]; V cv = gcr_val(g_gcv[k]); GC_CHILDREN(cv, { long ci = ((int *)c.u.p)[1] >> 1; if (!live[ci]) { live[ci] = 1; stk[sp++] = (int)ci; } }); }
    }
    for (i = 0; i < n; i++) if (!live[i]) ng++;
    free(cnt); free(stk);
    if (!ng) { free(live); g_gcnext = 2 * g_gcn > 1000 ? 2 * g_gcn : 1000; return; }
    garb = (GcRef *)malloc((size_t)ng * sizeof(GcRef));
    if (!garb) { free(live); return; }
    ng = 0; for (i = 0; i < n; i++) if (!live[i]) { garb[ng++] = g_gcv[i]; ++*(int *)(g_gcv[i] & ~(uintptr_t)7); } /* hold every garbage container while it is taken apart */
    free(live);
    for (i = 0; i < ng; i++) { /* destructors first, while everything is still intact */
        { V gv = gcr_val(garb[i]); if (gv.t == T_O) { Obj *o = (Obj *)gv.u.p; if (o->cls->fin && !(o->gx & 1)) { V a[1], r; o->gx |= 1; r = o->cls->fin(gv, 0, a); dec(r); } } }
    }
    for (i = 0; i < ng; i++) { /* break the cycles */
        V v = gcr_val(garb[i]);
        if (v.t == T_O) { Obj *o = (Obj *)v.u.p; int k; o->gx |= 1; for (k = 0; k < o->cls->nf; k++) { V f = o->f[k]; o->f[k] = mk(0); dec(f); } }
        else if (v.t == T_A) { Arr *a = (Arr *)v.u.p; long k; if (!a->num) for (k = 0; k < a->n; k++) { V f = a->v[k]; a->v[k] = mk(0); dec(f); } }
        else { Del *d = (Del *)v.u.p; V f = d->self; d->self = mk(0); dec(f); }
    }
    for (i = 0; i < ng; i++) dec(gcr_val(garb[i]));
    free(garb);
    g_gcnext = 2 * g_gcn > 1000 ? 2 * g_gcn : 1000;
}
static inline void gc_maybe(void) { if (g_gcn >= g_gcnext) gc_collect(); }
/* ---- operators ---- */
static double nr(V b) {
    if (b.t == T_N) return b.u.n;
    if (b.t == T_S) return str_num(b);
    rt_soft("Invalid right operand type in NUMBER expression");
    return 0;
}
static double nl(V a) {
    if (a.t == T_N) return a.u.n;
    if (a.t == T_S) rt_soft("Invalid operator in STRING expression"); else rt_soft("Invalid operand type");
    return 0;
}
static V op_add(V a, V b) { if (a.t == T_O) return ov_bin(OV_SUM, a, b);
    if (a.t == T_N) return mk(a.u.n + nr(b));
    if (a.t == T_S) {
        Str *x = (Str *)a.u.p, *r;
        if (b.t == T_S) {
            Str *y = (Str *)b.u.p;
            r = str_new(NULL, x->len + y->len);
            memcpy(r->d, x->d, x->len); memcpy(r->d + x->len, y->d, y->len);
            return VS(r);
        }
        if (b.t == T_N) {
            char buf[64]; int l = fmt_num(buf, b.u.n);
            r = str_new(NULL, x->len + l);
            memcpy(r->d, x->d, x->len); memcpy(r->d + x->len, buf, l);
            return VS(r);
        }
        rt_soft("Invalid operator in STRING expression");
        return mk(0);
    }
    if (a.t == T_A) {
        Arr *x = (Arr *)a.u.p, *r = arr_new(); long i;
        for (i = 0; i < x->n; i++) arr_push(r, inc(arr_at(x, i)), arr_key(x, i));
        if (b.t == T_A) {
            Arr *y = (Arr *)b.u.p;
            for (i = 0; i < y->n; i++) arr_push(r, inc(arr_at(y, i)), arr_key(y, i));
        } else arr_push(r, inc(b), NULL);
        return mkp(T_A, r);
    }
    rt_soft("Invalid operand type for +");
    return mk(0);
}
/* s += b on a string that nobody else holds: the text is added in place, so a string that grows step by step is not copied every time.
   p: where s is (NULL: not known); own: NULL, or the caller's own reference to s, which is given up. 0: not possible, nothing is done.
   The block grows in steps of about a quarter: 4, 5, 6 and 7 times a power of two. */
static inline size_t str_cap(unsigned int k) { return (size_t)(4 + (k & 3)) << (k >> 2); }
static int str_app(V *p, V *own, V b) {
    Str *s; const char *t; char nb[64]; size_t l, need;
    if (!p || p->t != T_S || (b.t != T_S && b.t != T_N)) return 0;
    s = (Str *)p->u.p;
    if (own ? own->t != T_S || own->u.p != p->u.p || s->rc != 2 : s->rc != 1) return 0;
    if (b.t == T_S) { t = ((Str *)b.u.p)->d; l = ((Str *)b.u.p)->len; } else { l = (size_t)fmt_num(nb, b.u.n); t = nb; }
    need = offsetof(Str, d) + s->len + l + 1;
    if (!s->gr || need > str_cap(s->gr)) {
        unsigned int k = s->gr ? s->gr : 12; int self = b.t == T_S && b.u.p == p->u.p; Str *n;
        while (str_cap(k) < need) k++;
        n = (Str *)realloc(s, str_cap(k));
        if (!n) rt_err("out of memory");
        n->gr = k; s = n; p->u.p = n;
        if (self) t = n->d; /* s += s */
    }
    memcpy(s->d + s->len, t, l);
    s->len += l; s->d[s->len] = 0;
    if (own) { s->rc = 1; *own = mk(0); }
    return 1;
}
/* where the member fid of o is, or the element i of o when a string is added to it; NULL: use the general way */
static inline V *mem_ptr(V o, int fid) { int i; if (o.t != T_O) return NULL; i = ((Obj *)o.u.p)->cls->fmap[fid]; return i < 0 ? NULL : &((Obj *)o.u.p)->f[i]; }
static V *elm_ptr(V o, V i, V b) {
    Arr *a = (Arr *)o.u.p; long x;
    if (b.t != T_S || o.t != T_A || a->num) return NULL;
    if (i.t == T_N) x = (long)i.u.n; else if (i.t == T_S) x = arr_find(a, (Str *)i.u.p); else return NULL;
    return x >= 0 && x < a->n ? &a->v[x] : NULL;
}
static V op_sub(V a, V b) { if (a.t == T_O) return ov_bin(OV_DIF, a, b); return mk(nl(a) - nr(b)); }
static V op_mul(V a, V b) { if (a.t == T_O) return ov_bin(OV_MUL, a, b); return mk(nl(a) * nr(b)); }
static V op_div(V a, V b) { if (a.t == T_O) return ov_bin(OV_DIV, a, b); double d = nr(b); if (d == 0) { rt_soft("Division by 0"); return mk(0); } return mk(nl(a) / d); }
static V op_rem(V a, V b) { if (a.t == T_O) return ov_bin(OV_REM, a, b); long long y = (long long)nr(b); if (!y) { rt_soft("Division by 0"); return mk(0); } return mk((double)((long long)nl(a) % y)); }
/* bit operations work on unsigned 32-bit integers, as in the interpreter ((unsigned int) casts, shift counts modulo 32) */
static inline unsigned int u32(double d) { return (d > -9.2e18 && d < 9.2e18) ? (unsigned int)(long long)d : 0u; }
static V op_shl(V a, V b) { if (a.t == T_O) return ov_bin(OV_SHL, a, b); return mk((double)(u32(nl(a)) << (u32(nr(b)) & 31))); }
static V op_shr(V a, V b) { if (a.t == T_O) return ov_bin(OV_SHR, a, b); return mk((double)(u32(nl(a)) >> (u32(nr(b)) & 31))); }
static V op_and(V a, V b) { if (a.t == T_O) return ov_bin(OV_AND, a, b); return mk((double)(u32(nl(a)) & u32(nr(b)))); }
static V op_xor(V a, V b) { if (a.t == T_O) return ov_bin(OV_XOR, a, b); return mk((double)(u32(nl(a)) ^ u32(nr(b)))); }
static V op_or(V a, V b) { if (a.t == T_O) return ov_bin(OV_OR, a, b); return mk((double)(u32(nl(a)) | u32(nr(b)))); }
#define nk(x) mk((double)(x))
static inline double d_div(double a, double b) { if (b == 0) { rt_soft("Division by 0"); return 0; } return a / b; }
static inline long long i_rem(long long a, long long b) { if (!b) { rt_soft("Division by 0"); return 0; } if (b == -1) return 0; return a % b; }
static V op_neg(V a) { return mk(-nl(a)); }
static V op_com(V a) { if (a.t == T_O) return ov_un(OV_COM, a); return mk((double)(~u32(nl(a)))); }
static V op_value(V a) { if (a.t == T_N) return a; if (a.t == T_S) return mk(str_num(a)); return mk(0); }
static V op_typeof(V a) {
    const char *s = a.t == T_N ? "numeric" : a.t == T_S ? "string" : a.t == T_A ? "array" : a.t == T_D ? "delegate" : "class";
    return VS(str_new(s, strlen(s)));
}
static V op_classof(V a) {
    const char *s = a.t == T_O ? ((Obj *)a.u.p)->cls->name : "";
    return VS(str_new(s, strlen(s)));
}

static int cmpv(V a, V b) {
    double x, y;
    if (a.t == T_S && b.t == T_S) {
        Str *p = (Str *)a.u.p, *q = (Str *)b.u.p;
        size_t m = p->len < q->len ? p->len : q->len;
        int c = memcmp(p->d, q->d, m);
        if (c) return c < 0 ? -1 : 1;
        return p->len < q->len ? -1 : p->len > q->len ? 1 : 0;
    }
    if (a.t == T_S && b.t == T_N) { /* as the interpreter: the left operand decides; a string on the left compares as text */
        Str *p = (Str *)a.u.p; char nb[32]; size_t nl = (size_t)fmt_num(nb, b.u.n), m = p->len < nl ? p->len : nl;
        int c = memcmp(p->d, nb, m);
        if (c) return c < 0 ? -1 : 1;
        return p->len < nl ? -1 : p->len > nl ? 1 : 0;
    }
    if ((a.t == T_N || a.t == T_S) && (b.t == T_N || b.t == T_S)) { /* a number on the left: the string is read as a number */
        x = a.t == T_N ? a.u.n : str_num(a);
        y = b.t == T_N ? b.u.n : str_num(b);
        return x < y ? -1 : x > y ? 1 : 0;
    }
    rt_soft("Invalid operands in comparison");
    return 0;
}
static int eqv_id(V a, V b);
static int eqv(V a, V b) {
    if (a.t == T_O && ov_has(a, OV_EQU)) return ov_bool(OV_EQU, a, b);
    return eqv_id(a, b);
}
static int nev(V a, V b) {
    if (a.t == T_O && ov_has(a, OV_NEQ)) return ov_bool(OV_NEQ, a, b);
    return !eqv_id(a, b);
}
static int eqv_id(V a, V b) {
    if (a.t == b.t) {
        if (a.t == T_N) return a.u.n == b.u.n;
        if (a.t == T_S) return cmpv(a, b) == 0;
        if (a.t == T_D) return ((Del *)a.u.p)->fn == ((Del *)b.u.p)->fn && ((Del *)a.u.p)->self.u.p == ((Del *)b.u.p)->self.u.p;
        return a.u.p == b.u.p;
    }
    if ((a.t == T_N && b.t == T_S) || (a.t == T_S && b.t == T_N)) return cmpv(a, b) == 0;
    return 0;
}
/* a comparison used as a value: a class operator returns its own value (a condition only needs its truth, see EQ ...) */
enum { REL_LT, REL_LE, REL_GT, REL_GE, REL_EQ, REL_NE };
static V relv(int k, V a, V b) {
    static const int ov[] = { OV_LES, OV_LEQ, OV_GRE, OV_GEQ, OV_EQU, OV_NEQ };
    if (ov_has(a, ov[k])) return ov_bin(ov[k], a, b);
    switch (k) {
    case REL_LT: return mk((double)(cmpv(a, b) < 0));
    case REL_LE: return mk((double)(cmpv(a, b) <= 0));
    case REL_GT: return mk((double)(cmpv(a, b) > 0));
    case REL_GE: return mk((double)(cmpv(a, b) >= 0));
    case REL_EQ: return mk((double)eqv_id(a, b));
    }
    return mk((double)!eqv_id(a, b));
}
#define NN(a, b) ((a).t == T_N && (b).t == T_N)
static int ltv(V a, V b) { if (ov_has(a, OV_LES)) return ov_bool(OV_LES, a, b); return cmpv(a, b) < 0; }
static int lev(V a, V b) { if (ov_has(a, OV_LEQ)) return ov_bool(OV_LEQ, a, b); return cmpv(a, b) <= 0; }
static int gtv(V a, V b) { if (ov_has(a, OV_GRE)) return ov_bool(OV_GRE, a, b); return cmpv(a, b) > 0; }
static int gev(V a, V b) { if (ov_has(a, OV_GEQ)) return ov_bool(OV_GEQ, a, b); return cmpv(a, b) >= 0; }
#define LT(a, b) (NN(a, b) ? (a).u.n < (b).u.n : ltv(a, b))
#define LE(a, b) (NN(a, b) ? (a).u.n <= (b).u.n : lev(a, b))
#define GT(a, b) (NN(a, b) ? (a).u.n > (b).u.n : gtv(a, b))
#define GE(a, b) (NN(a, b) ? (a).u.n >= (b).u.n : gev(a, b))
#define EQ(a, b) (NN(a, b) ? (a).u.n == (b).u.n : eqv(a, b))
#define NE(a, b) (NN(a, b) ? (a).u.n != (b).u.n : nev(a, b))
#define ADD(r, a, b) do { if (NN(a, b)) (r) = mk((a).u.n + (b).u.n); else (r) = op_add(a, b); } while (0)
#define SUB(r, a, b) do { if (NN(a, b)) (r) = mk((a).u.n - (b).u.n); else (r) = op_sub(a, b); } while (0)
#define MUL(r, a, b) do { if (NN(a, b)) (r) = mk((a).u.n * (b).u.n); else (r) = op_mul(a, b); } while (0)

/* s++ on a string: the string without its first character */
static V str_tail(V s) {
    Str *x = (Str *)s.u.p;
    if (!x->len) return inc(s);
    return mkp(T_S, str_new(x->d + 1, x->len - 1));
}
/* ---- objects ---- */
static Obj *obj_alloc(Cls *c) {
    Obj *o = (Obj *)pool_alloc(offsetof(Obj, f) + (size_t)c->nf * sizeof(V));
    int i;
    if (!o) rt_err("out of memory");
    o->rc = 1; o->cls = c;
    for (i = 0; i < c->nf; i++) o->f[i] = mk(0);
    gc_reg(mkp(T_O, o));
    return o;
}
static inline V mget(V o, int fid) {
    int i;
    if (o.t != T_O) { rt_soft("member access on a value that is not an object"); return mk(0); }
    i = ((Obj *)o.u.p)->cls->fmap[fid];
    if (i < 0) { rt_soft("undefined member"); return mk(0); }
    return ((Obj *)o.u.p)->f[i];
}
static void mset(V o, int fid, V val) { /* val owned, moved in */
    int i; V old;
    if (o.t != T_O) { rt_soft("member assignment on a value that is not an object"); dec(val); return; }
    i = ((Obj *)o.u.p)->cls->fmap[fid];
    if (i < 0) { rt_soft("undefined member"); dec(val); return; }
    old = ((Obj *)o.u.p)->f[i]; ((Obj *)o.u.p)->f[i] = val; dec(old);
}
static CC_COLD void rt_throw(V v) { /* v is owned and moves into the handler */
    g_ovw = NULL;
    if (g_try) { g_exc = v; g_inraise = 0; g_rdepth = g_try->rd; longjmp(g_try->jb, 1); }
    fflush(stdout);
    if (v.t == T_S) fprintf(stderr, "Runtime error: Uncaught exception: %s\n", ((Str *)v.u.p)->d);
    else if (v.t == T_O) {
        Obj *o = (Obj *)v.u.p; int i = g_fid_msg >= 0 ? o->cls->fmap[g_fid_msg] : -1;
        if (i >= 0 && o->f[i].t == T_S) fprintf(stderr, "Runtime error: Uncaught exception %s: %s\n", o->cls->name, ((Str *)o->f[i].u.p)->d);
        else fprintf(stderr, "Runtime error: Uncaught exception of class %s\n", o->cls->name);
    } else if (v.t == T_N) { char nb_[32]; fmt_num(nb_, v.u.n); fprintf(stderr, "Runtime error: Uncaught exception: %s\n", nb_); }
    else fprintf(stderr, "Runtime error: Uncaught exception\n");
    rt_trace(); exit(1);
}
static CC_COLD void rt_raise(const char *m) { Str *s; g_inraise = 1; s = str_new(m, strlen(m)); g_inraise = 0; rt_throw(mkp(T_S, s)); }
static void rt_dropargs(int argc, V *argv) { int i; for (i = 0; i < argc; i++) dec(argv[i]); } /* the arguments of a call that is not made */
static V call_m(V o, int mid, int argc, V *argv) {
    Fn f; V r;
    if (o.t != T_O) { rt_soft("method call on a value that is not an object"); rt_dropargs(argc, argv); return mk(0); }
    f = ((Obj *)o.u.p)->cls->mtab[mid];
    if (!f) { rt_soft("undefined method"); rt_dropargs(argc, argv); return mk(0); }
    inc(o); r = f(o, argc, argv); dec(o);
    return r;
}

/* ---- delegates and properties ---- */
static V mkdel(V self, Fn fn) {
    Del *d = (Del *)malloc(sizeof(Del));
    if (!d) rt_err("out of memory");
    d->rc = 1; d->self = inc(self); d->fn = fn; gc_reg(mkp(T_D, d)); return mkp(T_D, d);
}
static V rt_dcall(V d, int argc, V *argv) { /* the arguments are owned and handed over to the function */
    Del *x; V r;
    if (d.t != T_D) { rt_soft("call of a value that is not a delegate"); rt_dropargs(argc, argv); return mk(0); }
    x = (Del *)d.u.p; inc(d); r = x->fn(x->self, argc, argv); dec(d);
    return r;
}
/* member read that also understands properties and methods (as delegates); the result is owned */
static V mgetd(V o, int fid, int mid) {
    Obj *ob; int i;
    if (o.t != T_O) { rt_soft("member access on a value that is not an object"); return mk(0); }
    ob = (Obj *)o.u.p;
    if (fid >= 0) {
        i = ob->cls->fmap[fid];
        if (i >= 0) return inc(ob->f[i]);
        if (ob->cls->pgs && ob->cls->pgs[fid] >= 0) return inc(ob->f[ob->cls->pgs[fid]]);
        if (ob->cls->pget && ob->cls->pget[fid]) { V r; inc(o); r = ob->cls->pget[fid](o, 0, NULL); dec(o); return r; }
    }
    if (mid >= 0 && ob->cls->mtab[mid]) return mkdel(o, ob->cls->mtab[mid]);
    rt_soft(fid >= 0 && ((ob->cls->pset && ob->cls->pset[fid]) || (ob->cls->pss && ob->cls->pss[fid] >= 0)) ? "the property has no getter" : "undefined member");
    return mk(0);
}
/* member write that also understands properties; val is owned and moved in */
static void msetp(V o, int fid, V val) {
    Obj *ob; int i;
    if (o.t != T_O) { rt_soft("member assignment on a value that is not an object"); dec(val); return; }
    ob = (Obj *)o.u.p; i = ob->cls->fmap[fid];
    if (i >= 0) { V old = ob->f[i]; ob->f[i] = val; dec(old); return; }
    if (ob->cls->pss && ob->cls->pss[fid] >= 0) { V old = ob->f[ob->cls->pss[fid]]; ob->f[ob->cls->pss[fid]] = val; dec(old); return; } /* the setter is a member */
    if (ob->cls->pset && ob->cls->pset[fid]) {
        V ar[1], r; ar[0] = inc(val);
        inc(o); r = ob->cls->pset[fid](o, 1, ar); dec(o); dec(r); dec(val);
        return;
    }
    rt_soft(ob->cls->pget && ob->cls->pget[fid] ? "the property has no setter" : "undefined member");
    dec(val);
}
/* o.name(args): a method, or a member that holds a delegate */
static V call_m2(V o, int mid, int fid, int argc, V *argv) {
    Obj *ob; Fn f; V r;
    if (o.t != T_O) { rt_soft("method call on a value that is not an object"); rt_dropargs(argc, argv); return mk(0); }
    ob = (Obj *)o.u.p; f = ob->cls->mtab[mid];
    if (f) { inc(o); r = f(o, argc, argv); dec(o); return r; }
    if (fid >= 0) { V d = mgetd(o, fid, -1); r = rt_dcall(d, argc, argv); dec(d); return r; }
    rt_soft("undefined method"); rt_dropargs(argc, argv);
    return mk(0);
}

/* ---- builtins ---- */
/* echo of arrays, objects and delegates, in the format of the interpreter (Array_ToString):
   "Array {", one line per element "  [index,"key"] => value", nested arrays indented by two more levels,
   "This array" / "Parent array" for an array that contains itself or its parent, "Array" below level 10 */
GV(const char **g_mnames, ); GV(int g_nmnames, );   /* method names by id (set by init_classes) */
typedef struct { char *p; size_t n, cap; } RBuf;
static void rb_add(RBuf *b, const char *s, size_t n) {
    if (b->n + n + 1 > b->cap) { b->cap = (b->n + n + 1) * 2; b->p = (char *)realloc(b->p, b->cap); if (!b->p) rt_err("out of memory"); }
    memcpy(b->p + b->n, s, n); b->n += n; b->p[b->n] = 0;
}
static void rb_cs(RBuf *b, const char *s) { rb_add(b, s, strlen(s)); }
static void rt_delname(RBuf *b, V d) {
    Del *x = (Del *)d.u.p; const char *cn = ""; int i;
    if (x->self.t == T_O) {
        Cls *c = ((Obj *)x->self.u.p)->cls; cn = c->name;
        rb_cs(b, cn); rb_cs(b, "::");
        for (i = 0; i < g_nmnames; i++) if (c->mtab[i] == x->fn) { rb_cs(b, g_mnames[i]); return; }
        return;
    }
    rb_cs(b, "::");
}
static void rt_arrstr(RBuf *b, Arr *a, int level, Arr *parent) {
    long i; int l;
    for (l = 0; l < level; l++) rb_cs(b, "  ");
    rb_cs(b, "Array {\n");
    for (i = 0; i < a->n; i++) {
        V e = arr_at(a, i); char nb[64]; int nl_;
        if (arr_hole(a, i)) continue; /* an element that was never set is not shown */
        for (l = 0; l < level; l++) rb_cs(b, "  ");
        rb_cs(b, "  [");
        nl_ = fmt_num(nb, (double)i); rb_add(b, nb, nl_);
        if (arr_key(a, i)) { rb_cs(b, ",\""); rb_add(b, a->k[i]->d, a->k[i]->len); rb_cs(b, "\"] => "); }
        else rb_cs(b, "] => ");
        switch (e.t) {
        case T_N: nl_ = fmt_num(nb, e.u.n); rb_add(b, nb, nl_); break;
        case T_S: rb_add(b, ((Str *)e.u.p)->d, ((Str *)e.u.p)->len); break;
        case T_A: {
            Arr *x = (Arr *)e.u.p;
            if (x == a) rb_cs(b, "This array");
            else if (x == parent) rb_cs(b, "Parent array");
            else if (level > 10) rb_cs(b, "Array");
            else { rb_cs(b, "\n"); rt_arrstr(b, x, level + 2, a); }
            break;
        }
        case T_O: rb_cs(b, ((Obj *)e.u.p)->cls->name); break;
        case T_D: rt_delname(b, e); break;
        }
        rb_cs(b, "\n");
    }
    for (l = 0; l < level; l++) rb_cs(b, "  ");
    rb_cs(b, "}");
}
static void rt_echo(V v) {
    if (v.t == T_N) { char b[64]; int l = fmt_num(b, v.u.n); fwrite(b, 1, l, stdout); }
    else if (v.t == T_S) fwrite(((Str *)v.u.p)->d, 1, ((Str *)v.u.p)->len, stdout);
    else if (v.t == T_O) fputs(((Obj *)v.u.p)->cls->name, stdout);
    else {
        RBuf b = { 0, 0, 0 };
        if (v.t == T_A) rt_arrstr(&b, (Arr *)v.u.p, 0, NULL); else rt_delname(&b, v);
        if (b.p) fwrite(b.p, 1, b.n, stdout);
        free(b.p);
    }
}
static double rt_now(void) {
#ifdef _WIN32
    FILETIME ft; ULARGE_INTEGER u;
    GetSystemTimeAsFileTime(&ft); u.LowPart = ft.dwLowDateTime; u.HighPart = ft.dwHighDateTime;
    return (double)(u.QuadPart / 10000ULL) - 11644473600000.0;
#else
    struct timeval tv; gettimeofday(&tv, NULL);
    return (double)tv.tv_sec * 1000.0 + (double)(tv.tv_usec / 1000);
#endif
}
static double rt_clock(void) { return (double)(long long)(((double)clock() / CLOCKS_PER_SEC) * 1000); }
static double rt_round(double d, int digits) {
    double mul = 1; int i, neg = digits < 0;
    for (i = 0; i < (neg ? -digits : digits); i++) mul *= 10;
    if (neg) d /= mul; else d *= mul;
    d = d < 0 ? -(double)(long long)(-d + 0.5) : (double)(long long)(d + 0.5);
    return neg ? d * mul : d / mul;
}

/* ---- interpreter built-in functions (math, time, log) ---- */
#define BF_NEED(n, name) do { if (argc < (n)) { rt_soft("function " name " expects " #n " parameter(s)"); return mk(0); } } while (0)
#define BF1(name, expr) static V bf0_##name(int argc, V *argv) { double x; BF_NEED(1, #name); x = nr(argv[0]); (void)x; return mk(expr); }
#define BF2(name, expr) static V bf0_##name(int argc, V *argv) { double x, y; BF_NEED(2, #name); x = nr(argv[0]); y = nr(argv[1]); (void)x; (void)y; return mk(expr); }
BF1(abs, fabs(x)) BF1(acos, acos(x)) BF1(acosh, acosh(x)) BF1(asin, asin(x)) BF1(asinh, asinh(x))
BF1(atan, atan(x)) BF1(atanh, atanh(x)) BF2(atan2, atan2(x, y)) BF1(cbrt, cbrt(x)) BF1(ceil, ceil(x))
BF1(cos, cos(x)) BF1(cosh, cosh(x)) BF1(exp, exp(x)) BF1(expm1, expm1(x)) BF1(floor, floor(x))
BF2(hypot, hypot(x, y)) BF1(log, log(x)) BF1(log1p, log1p(x)) BF1(log10, log10(x)) BF1(log2, log2(x))
BF2(pow, pow(x, y)) BF1(round, round(x)) BF1(sin, sin(x)) BF1(sinh, sinh(x)) BF1(sqrt, sqrt(x))
BF1(tan, tan(x)) BF1(tanh, tanh(x)) BF1(trunc, trunc(x))
static V bf0_rand(int argc, V *argv) { (void)argc; (void)argv; return mk((double)rand()); }
static V bf0_srand(int argc, V *argv) { BF_NEED(1, "srand"); srand((unsigned)(long long)nr(argv[0])); return mk(0); }
static V bf0_milliseconds(int argc, V *argv) { (void)argc; (void)argv; return mk(rt_now()); }
static V bf0_time(int argc, V *argv) { (void)argc; (void)argv; return mk((double)time(NULL)); }
static V bf0_timezone(int argc, V *argv) {
    (void)argc; (void)argv;
#ifdef _WIN32
    tzset(); return mk((double)(_timezone / 60));
#else
    tzset(); return mk((double)(timezone / 60));
#endif
}
static V rt_tm_array(struct tm *t) {
    Arr *a = arr_new();
    if (t) {
#define TMK(k, v) arr_push(a, mk((double)(v)), str_new(k, strlen(k)))
        TMK("tm_hour", t->tm_hour); TMK("tm_isdst", t->tm_isdst); TMK("tm_mday", t->tm_mday); TMK("tm_min", t->tm_min);
        TMK("tm_mon", t->tm_mon); TMK("tm_sec", t->tm_sec); TMK("tm_wday", t->tm_wday); TMK("tm_yday", t->tm_yday); TMK("tm_year", t->tm_year);
#undef TMK
    }
    return mkp(T_A, a);
}
static V bf0_localtime(int argc, V *argv) { time_t t; BF_NEED(1, "localtime"); t = (time_t)nr(argv[0]); return rt_tm_array(localtime(&t)); }
static V bf0_gmtime(int argc, V *argv) { time_t t; BF_NEED(1, "gmtime"); t = (time_t)nr(argv[0]); return rt_tm_array(gmtime(&t)); }
static V bf0___epoch(int argc, V *argv) {
    struct tm tm; time_t z = 0; int local; double r;
    BF_NEED(8, "__epoch"); local = (int)nr(argv[7]);
    { struct tm *b = local ? localtime(&z) : gmtime(&z); tm = *b; }
    if (!local) tm.tm_isdst = -1;
    tm.tm_year = (int)nr(argv[0]) - 1900; tm.tm_mon = (int)nr(argv[1]); tm.tm_mday = (int)nr(argv[2]);
    tm.tm_hour = (int)nr(argv[3]); tm.tm_min = (int)nr(argv[4]); tm.tm_sec = (int)nr(argv[5]);
    r = (double)mktime(&tm) * 1000.0 + (double)(int)nr(argv[6]);
    if (local) {
#ifdef _WIN32
        tzset(); r -= (double)_timezone * 1000.0;
#else
        r -= (double)timezone * 1000.0;
#endif
    }
    return mk(r);
}
static V bf0_formatdate(int argc, V *argv) {
    char buf[80]; time_t t; struct tm *tm; size_t n;
    BF_NEED(2, "formatdate");
    if (argv[1].t != T_S) { rt_soft("formatdate: parameter 2 must be a string"); return mk(0); }
    t = (time_t)(nr(argv[0]) / 1000); tm = gmtime(&t);
    n = tm ? strftime(buf, sizeof buf, ((Str *)argv[1].u.p)->d, tm) : 0;
    return VS(str_new(buf, n));
}
static V bf0_callstack(int argc, V *argv) { (void)argc; (void)argv; return mkp(T_A, arr_new()); }

/* log_*: the logger used by console (same output format as the interpreter) */
GV(int g_log_level, ); GV(int g_log_quiet, ); GV(int g_log_colors, = -2); GV(FILE *g_log_file, );
static const char *rt_lvl_names[] = { "TRACE", "DEBUG", "INFO", "WARN", "ERROR", "FATAL" };
static const char *rt_lvl_colors[] = { "\x1b[94m", "\x1b[36m", "\x1b[32m", "\x1b[33m", "\x1b[31m", "\x1b[35m" };
static void rt_log(int level, const char *file, int line, const char *data) {
    struct timeval_ { double ms; } tv_; time_t t; struct tm *lt; int ms; char buf[16];
    if (level < g_log_level || level < 0 || level > 5) return;
    if (g_log_colors == -2) {
#ifdef _WIN32
        { HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE); DWORD m = 0; GetConsoleMode(h, &m); g_log_colors = SetConsoleMode(h, m | 0x0004) ? 1 : 0; }
#else
        g_log_colors = 1;
#endif
    }
    tv_.ms = rt_now(); t = (time_t)(tv_.ms / 1000); ms = (int)(tv_.ms - (double)t * 1000.0); lt = localtime(&t);
    if (!g_log_quiet) {
        fflush(stdout);
        buf[strftime(buf, sizeof buf, "%H:%M:%S", lt)] = 0;
        if (g_log_colors == -1) fprintf(stderr, "%-5s %s:%d: %s\n", rt_lvl_names[level], file, line, data);
        else if (g_log_colors) fprintf(stderr, "%s.%03d %s%-5s\x1b[0m \x1b[90m%s:%d:\x1b[0m %s\n", buf, ms, rt_lvl_colors[level], rt_lvl_names[level], file, line, data);
        else fprintf(stderr, "%s.%03d %-5s %s:%d: %s\n", buf, ms, rt_lvl_names[level], file, line, data);
        fflush(stderr);
    }
    if (g_log_file) {
        char b2[32]; b2[strftime(b2, sizeof b2, "%Y-%m-%d %H:%M:%S", lt)] = 0;
        fprintf(g_log_file, "%s.%03d %-5s %s:%d: %s\n", b2, ms, rt_lvl_names[level], file, line, data);
        fflush(g_log_file);
    }
}
static const char *rt_cstr(V v, const char *fn) { if (v.t != T_S) { char m[96]; sprintf(m, "%s: a string parameter is expected", fn); rt_soft(m); return ""; } return ((Str *)v.u.p)->d; }
static V bf0_log_log(int argc, V *argv) {
    BF_NEED(4, "log_log");
    rt_log((int)nr(argv[0]), rt_cstr(argv[1], "log_log"), (int)nr(argv[2]), rt_cstr(argv[3], "log_log"));
    return mk(1);
}
static V bf0_log_level(int argc, V *argv) { BF_NEED(1, "log_level"); g_log_level = (int)nr(argv[0]); return mk(1); }
static V bf0_log_quiet(int argc, V *argv) { BF_NEED(1, "log_quiet"); g_log_quiet = nr(argv[0]) != 0; return mk(1); }
static V bf0_log_colors(int argc, V *argv) { BF_NEED(1, "log_colors"); g_log_colors = (int)nr(argv[0]); return mk(1); }
static V bf0_log_file(int argc, V *argv) {
    const char *p;
    BF_NEED(1, "log_file"); p = rt_cstr(argv[0], "log_file");
    if (g_log_file) fclose(g_log_file);
    g_log_file = fopen(p, "ab"); if (!g_log_file) g_log_file = fopen(p, "wb");
    return mk(g_log_file ? 1 : 0);
}

/* the callee owns its arguments: every built-in releases them after the call */
#define BFW(name) static V bf_##name(int argc, V *argv) { V r = bf0_##name(argc, argv); int i; for (i = 0; i < argc; i++) dec(argv[i]); return r; }
BFW(abs) BFW(acos) BFW(acosh) BFW(asin) BFW(asinh) BFW(atan) BFW(atanh) BFW(atan2) BFW(cbrt) BFW(ceil) BFW(cos) BFW(cosh) BFW(exp) BFW(expm1) BFW(floor) BFW(hypot) BFW(log) BFW(log1p) BFW(log10) BFW(log2) BFW(pow) BFW(round) BFW(sin) BFW(sinh) BFW(sqrt) BFW(tan) BFW(tanh) BFW(trunc) BFW(rand) BFW(srand) BFW(milliseconds) BFW(time) BFW(timezone) BFW(localtime) BFW(gmtime) BFW(__epoch) BFW(formatdate) BFW(callstack) BFW(log_log) BFW(log_level) BFW(log_quiet) BFW(log_colors) BFW(log_file)
