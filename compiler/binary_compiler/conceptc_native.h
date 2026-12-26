/* ---- native module proxy -------------------------------------------------
 * Loads Concept binary modules (.so / .dll) at run time and calls their
 * functions through the standard Concept module ABI:
 *
 *   void *CONCEPT_<name>(ParamList *, VariableDATA **, VariableDATA *,
 *                        SetVariable, GetVariable, socket, keys..., Invoke);
 *
 * The module never sees our values directly: every variable is an opaque NVar
 * cell and everything goes through the callbacks (GetVariable, SetVariable,
 * Invoke, class member get/set), exactly as in the Concept interpreter.
 */
#ifndef _WIN32
#include <dlfcn.h>
#include <pthread.h>
#define N_SYM(h, n) dlsym((h), (n))
#else
#define N_SYM(h, n) ((void *)GetProcAddress((HMODULE)(h), (n)))
#endif
#include <stdarg.h>
#include <stdint.h>

#define N_CANNOT -10
#define N_INVALID -20
enum { NT_UNDEF = 1, NT_NUMBER = 2, NT_STRING = 3, NT_CLASS = 4, NT_ARRAY = 5, NT_DELEGATE = 6 };

/* a variable as seen by a module; an "alias" points into an array element */
typedef struct NVar { V own; V keep; Arr *arr; long idx; V *ext; int links; int dirty; int alias; } NVar;
typedef struct NParams { int *PARAM_INDEX; int COUNT; void *PIF; } NParams;

typedef int (*NSetFn)(NVar *, int, const char *, double);
typedef int (*NGetFn)(NVar *, int *, char **, double *);
typedef int (*NCSetFn)(void *, const char *, int, const char *, double);
typedef int (*NCGetFn)(void *, const char *, int *, char **, double *);
typedef int (*NInvFn)(int, ...);
typedef void *(*NFn)(NParams *, NVar **, NVar *, NSetFn, NGetFn, int, char *, char *, char *, NCSetFn, NCGetFn, NInvFn);
typedef void *(*NInitFn)(long, void *, NInvFn);

typedef struct NClassReg { const char *name; V (*ctor)(int, V *); V (*alloc)(void); } NClassReg;
typedef struct NMPar { Fn f; int np, nmin; } NMPar;   /* parameters of every compiled method (delegate introspection) */
typedef struct NMod { void *h; char *name; } NMod;
typedef struct NConst { char *name; V v; int call; } NConst; /* call: the value is "name()" and not evaluated yet */

GV(const char *const *n_fidn, ); GV(int n_nfid, );
GV(const NClassReg *n_cls, ); GV(int n_ncls, );
GV(const NMPar *n_mpar, ); GV(int n_nmpar, );
GV(NMod *n_mods, ); GV(int n_nmods, );
GV(NConst *n_consts, ); GV(int n_nconsts, );
GV(TLS NVar **n_aliases, ); GV(TLS int n_nalias, ); GV(TLS int n_calias, );
GV(void *n_tdata, );
/* the context of an interpreter (the program, or a worker): this is the "HANDLER" modules receive */
#define N_WMAGIC 0x57434358
typedef struct { void *data; void (*destroy)(void *); } NPData;
typedef struct WCtx { int magic; NPData pdata[255]; Arr *globals; int sandbox; } WCtx;
GV(WCtx n_main, = { N_WMAGIC });
GV(TLS WCtx *n_cur, = &n_main);
static void n_worker_exit(void) {
#ifdef _WIN32
    ExitThread(0);
#else
    pthread_exit(NULL);
#endif
}
static WCtx *n_wctx(void *h) { WCtx *w = (WCtx *)h; return (w && w->magic == N_WMAGIC) ? w : &n_main; }
GV(const char *n_modpath, = "");  /* default module search path baked in by the compiler */
GV(const char *n_argv0, = "");

static char *n_dup(const char *s) { size_t l = strlen(s) + 1; char *r = (char *)malloc(l); if (!r) rt_err("out of memory"); memcpy(r, s, l); return r; }

/* a delegate as seen by modules: the object, and the id (+1) of the method */
static int n_delmid(Del *d) {
    int i;
    if (d->self.t != T_O) return -1;
    for (i = 0; i < g_nmnames; i++) if (((Obj *)d->self.u.p)->cls->mtab[i] == d->fn) return i;
    return -1;
}
/* ---- value <-> module variable conversion ---- */
static void n_vget(V *v, int *type, char **s, double *n) {
    switch (v->t) {
    case T_S: *type = NT_STRING; *s = ((Str *)v->u.p)->d; *n = (double)((Str *)v->u.p)->len; break;
    case T_A: *type = NT_ARRAY;  *s = (char *)v->u.p; *n = 0; break;
    case T_O: *type = NT_CLASS;  *s = (char *)v->u.p; *n = 0; break;
    case T_D: { Del *d = (Del *)v->u.p; *type = NT_DELEGATE; *s = d->self.t == T_O ? (char *)d->self.u.p : 0; *n = (double)(n_delmid(d) + 1); break; }
    default:  *type = NT_NUMBER; *s = 0; *n = v->u.n; break;
    }
}
static void n_vset(V *slot, int type, const char *s, double n) {
    V nv; V old = *slot;
    switch (type) {
    case NT_NUMBER: nv = mk(n); break;
    case NT_STRING: case -1: case -2:
        nv = (n != 0) ? VS(str_new(s, (size_t)n)) : VS(str_new(s, s ? strlen(s) : 0));
        if (type == -1 && s) free((void *)s); /* buffer handed over by the module */
        break;
    case NT_ARRAY: nv = s ? inc(mkp(T_A, (void *)s)) : mk(0); break;
    case NT_CLASS: nv = s ? inc(mkp(T_O, (void *)s)) : mk(0); break;
    case NT_DELEGATE: {
        Obj *o = (Obj *)s; int mid = (int)n - 1;
        if (o && mid >= 0 && mid < g_nmnames && o->cls->mtab[mid]) nv = mkdel(mkp(T_O, (void *)o), o->cls->mtab[mid]); else nv = mk(0);
        break; }
    default: nv = mk(0); break;
    }
    *slot = nv; dec(old);
}
static V *n_slot(NVar *x) { return x->ext ? x->ext : x->arr ? &x->arr->v[x->idx] : &x->own; }
static int n_get(NVar *x, int *type, char **s, double *n) {
    if (!x) return -1;
    n_vget(n_slot(x), type, s, n); return 0;
}
static int n_set(NVar *x, int type, const char *s, double n) {
    if (!x) return -1;
    n_vset(n_slot(x), type, s, n); x->dirty = 1; return 0;
}
static NVar *n_newvar(void) {
    NVar *x = (NVar *)calloc(1, sizeof(NVar));
    if (!x) rt_err("out of memory");
    x->own = mk(0); x->links = 1; return x;
}
static void n_freevar(NVar *x) {
    if (!x) return;
    if (x->alias) return; /* aliases are released when the native call returns */
    if (x->links > 0 && --x->links > 0) return;
    dec(x->own); free(x);
}
static void n_track(NVar *x) {
    if (n_nalias == n_calias) { n_calias = n_calias ? n_calias * 2 : 16; n_aliases = (NVar **)realloc(n_aliases, n_calias * sizeof(NVar *)); }
    n_aliases[n_nalias++] = x;
}
static NVar *n_alias(Arr *a, long idx) {
    arr_full(a);
    NVar *x = (NVar *)calloc(1, sizeof(NVar));
    if (!x) rt_err("out of memory");
    x->arr = a; x->idx = idx; x->links = 1; x->alias = 1; x->keep = inc(mkp(T_A, a));
    n_track(x);
    return x;
}
static void n_release_aliases(int mark) {
    while (n_nalias > mark) { NVar *x = n_aliases[--n_nalias]; dec(x->keep); free(x); }
}

/* ---- arrays ---- */
static Arr *n_arr(NVar *x) { V *s; Arr *a; if (!x) return NULL; s = n_slot(x); if (s->t != T_A) return NULL; a = (Arr *)s->u.p; arr_full(a); /* modules see tagged values and keys */ return a; }
static long n_ensure(Arr *a, long idx) { while (a->n < idx) arr_push_hole(a); if (a->n == idx) arr_push(a, mk(0), NULL); else if (a->hb) a->hb[idx] = 0; return idx; }
static long n_findkey(Arr *a, const char *key, int create) {
    Str *k = str_new(key, strlen(key)); long i = arr_find(a, k);
    if (i < 0 && create) { arr_push(a, mk(0), k); i = a->n - 1; }
    dec(VS(k));
    return i;
}

/* ---- class members (objects created by the compiled program) ---- */
static V *n_member(void *obj, const char *name) {
    Obj *o = (Obj *)obj; int i;
    if (!o) return NULL;
    for (i = 0; i < n_nfid; i++)
        if (!strcmp(n_fidn[i], name)) { int s = o->cls->fmap[i]; return s < 0 ? NULL : &o->f[s]; }
    return NULL;
}
static int n_fidof(const char *name) { int i; for (i = 0; i < n_nfid; i++) if (!strcmp(n_fidn[i], name)) return i; return -1; }
static NVar *n_extvar(V *slot, V keep) { /* a variable that is a member slot (valid until the native call returns) */
    NVar *a = (NVar *)calloc(1, sizeof(NVar));
    if (!a) rt_err("out of memory");
    a->links = 1; a->alias = 1; a->own = mk(0); a->ext = slot; a->keep = inc(keep); n_track(a); return a;
}
static int n_cget(void *obj, const char *name, int *type, char **s, double *n) {
    V *m = n_member(obj, name);
    if (!m) { /* a property, or a method (as a delegate) */
        int fid = n_fidof(name), i; Obj *o = (Obj *)obj; V ov = mkp(T_O, obj);
        if (!o || fid < 0) return -1;
        if (o->cls->pgs && o->cls->pgs[fid] >= 0) m = &o->f[o->cls->pgs[fid]];
        else if (o->cls->pget && o->cls->pget[fid]) {
            NVar *c = n_newvar(); c->alias = 1; c->keep = mk(0); c->own = mgetd(ov, fid, -1); n_track(c); m = &c->own;
        } else {
            for (i = 0; i < g_nmnames; i++) if (!strcmp(g_mnames[i], name) && o->cls->mtab[i]) {
                NVar *c = n_newvar(); c->alias = 1; c->keep = mk(0); c->own = mkdel(ov, o->cls->mtab[i]); n_track(c); m = &c->own; break; }
        }
        if (!m) return -1;
    }
    n_vget(m, type, s, n); return 0;
}
static int n_cset(void *obj, const char *name, int type, const char *s, double n) {
    V *m = n_member(obj, name);
    if (!m) {
        int fid = n_fidof(name); Obj *o = (Obj *)obj;
        if (!o || fid < 0) return -1;
        if (o->cls->pgs && o->cls->pgs[fid] >= 0) m = &o->f[o->cls->pgs[fid]];
        else if (o->cls->pset && o->cls->pset[fid]) { V t = mk(0); n_vset(&t, type, s, n); msetp(mkp(T_O, obj), fid, t); return 0; }
        else return -1;
    }
    n_vset(m, type, s, n); return 0;
}

/* ---- INVOKE_GET_SERIAL_CLASS: the members of an object (variables first, then methods) ---- */
static const char *n_slotname(Cls *c, int slot) { int i; for (i = 0; i < n_nfid; i++) if (c->fmap[i] == slot) return n_fidn[i]; return ""; }
static int n_serial(void *obj, int max, char **cname, char **members, unsigned char *flags, char *access, char *types, char **szv, double *nd, void **cd, void **vd) {
    Obj *o = (Obj *)obj; Cls *c; int i, idx = 0, total, nm = 0;
    if (!o) return N_CANNOT;
    c = o->cls;
    if (cname) *cname = (char *)c->name;
    for (i = 0; i < g_nmnames; i++) if (c->mtab[i]) nm++;
    total = c->nf + nm;
    if (max <= 0 || !members) return total;
    for (i = 0; i < c->nf && idx < max; i++, idx++) {
        V *v = &o->f[i]; int t; char *s; double n;
        members[idx] = (char *)n_slotname(c, i); flags[idx] = 0; access[idx] = 1;
        n_vget(v, &t, &s, &n); types[idx] = (char)t; szv[idx] = 0; nd[idx] = 0; cd[idx] = 0; vd[idx] = (void *)n_extvar(v, mkp(T_O, o));
        switch (t) {
        case NT_STRING: szv[idx] = s; nd[idx] = n; break;
        case NT_NUMBER: nd[idx] = n; break;
        case NT_CLASS: szv[idx] = (char *)((Obj *)s)->cls->name; cd[idx] = s; break;
        case NT_ARRAY: cd[idx] = s; break;
        case NT_DELEGATE: {
            Del *d = (Del *)v->u.p; int mid = n_delmid(d);
            cd[idx] = s; szv[idx] = d->self.t == T_O ? (char *)((Obj *)d->self.u.p)->cls->name : 0;
            nd[idx] = (double)(intptr_t)(mid >= 0 ? g_mnames[mid] : ""); break; }
        }
    }
    for (i = 0; i < g_nmnames && idx < max; i++) if (c->mtab[i]) {
        members[idx] = (char *)g_mnames[i]; flags[idx] = (unsigned char)(strncmp(g_mnames[i], "__op_", 5) ? 1 : 0x80); access[idx] = 1;
        types[idx] = -1; szv[idx] = 0; nd[idx] = 0; cd[idx] = 0; vd[idx] = 0; idx++;
    }
    return total - idx;
}
static int n_hasmember(void *obj, const char *name) {
    Obj *o = (Obj *)obj; int fid, i;
    if (!o) return 0;
    fid = n_fidof(name);
    if (fid >= 0 && (o->cls->fmap[fid] >= 0 || (o->cls->pgs && o->cls->pgs[fid] >= 0) || (o->cls->pget && o->cls->pget[fid]) || (o->cls->pset && o->cls->pset[fid]))) return 1;
    for (i = 0; i < g_nmnames; i++) if (!strcmp(g_mnames[i], name) && o->cls->mtab[i]) return 1;
    return 0;
}
static const NMPar *n_parinfo(Fn f) { int i; for (i = 0; i < n_nmpar; i++) if (n_mpar[i].f == f) return &n_mpar[i]; return NULL; }
/* calls a delegate; a thrown value is returned in *exc */
static V n_calldel(V d, int argc, V *argv, V *exc, int *thrown) {
    TryF tf; V r = mk(0);
    tf.prev = g_try; tf.sp = g_sp; tf.rd = g_rdepth; g_try = &tf; *thrown = 0;
    if (!setjmp(tf.jb)) { r = rt_dcall(d, argc, argv); g_try = tf.prev; }
    else { g_try = tf.prev; g_sp = tf.sp; *exc = g_exc; g_exc = mk(0.0); *thrown = 1; r = mk(0); }
    return r;
}
GV(long n_idgen, );
GV(Fn n_find_ctor_none, );
static const NClassReg *n_findcls(const char *name) { int i; for (i = 0; i < n_ncls; i++) if (!strcmp(n_cls[i].name, name)) return &n_cls[i]; return NULL; }

/* ---- constants defined by modules ---- */
static void n_defconst(const char *name, const char *value) {
    char *end; double d; V v; int i;
    d = strtod(value, &end);
    if (*value && !*end) v = mk(d);
    else {
        size_t l = strlen(value);
        if (l >= 2 && value[0] == '"' && value[l - 1] == '"') v = VS(str_new(value + 1, l - 2));
        else v = VS(str_new(value, l));
    }
    for (i = 0; i < n_nconsts; i++) if (!strcmp(n_consts[i].name, name)) { dec(n_consts[i].v); n_consts[i].v = v; break; }
    if (i < n_nconsts) { n_consts[i].call = v.t == T_S && strlen(value) > 2 && !strcmp(value + strlen(value) - 2, "()"); return; }
    n_consts = (NConst *)realloc(n_consts, (n_nconsts + 1) * sizeof(NConst));
    n_consts[n_nconsts].name = n_dup(name); n_consts[n_nconsts].v = v;
    n_consts[n_nconsts].call = v.t == T_S && strlen(value) > 2 && !strcmp(value + strlen(value) - 2, "()");
    n_nconsts++;
}
static NFn n_find(const char *name);
static V rt_ncall(const char *name, void **cache, int argc, V *argv, unsigned *dm);
/* A module may define a constant as a call, such as ON_MSWINDOWS = "_MSWINDOWS()": the interpreter compiles that text,
   here the function is called the first time the constant is used. */
static void n_evalconst(NConst *c) {
    char fname[128]; size_t l = ((Str *)c->v.u.p)->len - 2; void *cache; unsigned dm = 0; V r;
    if (l >= sizeof fname) return;
    memcpy(fname, ((Str *)c->v.u.p)->d, l); fname[l] = 0;
    cache = (void *)n_find(fname);
    if (!cache) return; /* not a module function: the text is kept */
    r = rt_ncall(fname, &cache, 0, NULL, &dm);
    if (r.t == T_N) { c->v = r; c->call = 0; } else dec(r);
}
static V rt_nconst(const char *name) {
    int i;
    for (i = 0; i < n_nconsts; i++) if (!strcmp(n_consts[i].name, name)) { if (n_consts[i].call) n_evalconst(&n_consts[i]); return n_consts[i].v; }
    rt_errf("undefined variable or constant '%s' (not defined by any imported module)", name);
    return mk(0);
}

/* ---- Invoke: the callback table every module receives ---- */
#define NI_SET_VARIABLE 0x01
#define NI_GET_VARIABLE 0x02
#define NI_SET_CLASS_MEMBER 0x03
#define NI_GET_CLASS_MEMBER 0x04
#define NI_FREE_VARIABLE 0x05
#define NI_CREATE_ARRAY 0x06
#define NI_GET_ARRAY_ELEMENT 0x07
#define NI_SET_ARRAY_ELEMENT 0x08
#define NI_GET_ARRAY_COUNT 0x09
#define NI_GET_ARRAY_ELEMENT_BY_KEY 0x0A
#define NI_SET_ARRAY_ELEMENT_BY_KEY 0x0B
#define NI_LOCK_VARIABLE 0x0E
#define NI_GET_ARRAY_KEY 0x0F
#define NI_GET_ARRAY_INDEX 0x10
#define NI_CREATE_VARIABLE 0x11
#define NI_DEFINE_CONSTANT 0x12
#define NI_ARRAY_VARIABLE 0x13
#define NI_ARRAY_VARIABLE_BY_KEY 0x14
#define NI_GET_CLASS_VARIABLE 0x15
#define NI_CREATE_OBJECT 0x17
#define NI_CLI_ARGUMENTS 0x26
#define NI_ARRAY_ELEMENT_IS_SET 0x29
#define NI_GET_THREAD_DATA 0x2C
#define NI_SET_THREAD_DATA 0x2D
#define NI_NEW_BUFFER 0x2F
#define NI_DELETE_BUFFER 0x30
#define NI_PRINT 0x31
#define NI_FREE_VARIABLE_REFERENCE 0x34
#define NI_CREATE_VARIABLE_2 0x4A
#define NI_SET_VARIABLE_WITH_GC 0x3F
#define NI_MALLOC 0x5D
#define NI_REALLOC 0x5E
#define NI_FREE 0x5F
#define NI_ARRAY_KEYS 0x64
#define NI_FILENAME 0x65
#define NI_IS_SANDBOX 0x66
#define NI_CREATE_ARRAY_2 0x81
#define NI_CALL_DELEGATE 0x0C
#define NI_COUNT_DELEGATE_PARAMS 0x0D
#define NI_GET_APPLICATION_INFO 0x18
#define NI_GET_SERIAL_CLASS 0x19
#define NI_GET_SERIAL_CLASS_NO_DEFAULTS 0x1A
#define NI_GET_MEMBER_FROM_ID 0x21
#define NI_DYNAMIC_LOCK 0x22
#define NI_HAS_MEMBER 0x23
#define NI_OBJECT_LINKS 0x24
#define NI_VAR_LINKS 0x25
#define NI_SORT_ARRAY_BY_KEYS 0x27
#define NI_GET_DELEGATE_NAMES 0x2A
#define NI_GET_USERDATA 0x2B
#define NI_CALL_DELEGATE_THREAD 0x32
#define NI_CREATE_DELEGATE 0x33
#define NI_CALL_DELEGATE_THREAD_SAFE 0x35
#define NI_CREATE_OBJECT_NOCONSTRUCTOR 0x3B
#define NI_DYNAMIC_UNLOCK 0x3C
#define NI_CALL_DELEGATE_THREAD_SPINLOCK 0x3D
#define NI_BYTECODE_FREE 0x40
#define NI_PROFILER 0x41
#define NI_MULTITHREADED 0x42
#define NI_SETSENDMESSAGEFUNCTION 0x49
#define NI_CREATE_OBJECT_3 0x4D
#define NI_CHECK_REACHABILITY 0x4E
#define NI_GET_CALLSTACK 0x4F
#define NI_CREATE_INDEPENDENT_WORKER 0x5A
#define NI_WORKER_ERRORS 0x5B
#define NI_CREATE_WORKER 0x61
#define NI_FREE_WORKER 0x62
#define NI_GETGLOBALS 0x50
#define NI_GETID 0x51
#define NI_GETPROTODATA 0x52
#define NI_SETPROTODATA 0x53
#define NI_MEMBER_NAME 0x55
#define NI_CLASS_NAME 0x56
#define NI_COUNT_DELEGATE_PARAMS2 0x57
#define NI_MEMBER_INFO 0x58
#define NI_GET_KEYS 0x59
#define NI_PROFILE_MEMORY 0x60
#define NI_CREATE_OBJECT_2 0x63
#define NI_SET_SANDBOX 0x67
#define NI_GET_RELOC_MEMBER_FROM_ID 0x3A
#define NI_ARRAY_DELETE 0x80
#define NI_ENSURE_STRING_BUFFER 0x83
#define NI_RESIZE_STRING 0x84
#define NI_REUSE_STRING 0x85

static int n_invoke(int type, ...) {
    va_list ap; int res = 0;
    va_start(ap, type);
    switch (type) {
    case NI_SET_VARIABLE: case NI_SET_VARIABLE_WITH_GC: {
        NVar *x = va_arg(ap, NVar *); int t = va_arg(ap, int); const char *s = va_arg(ap, const char *); double n = va_arg(ap, double);
        res = n_set(x, t, s, n); break; }
    case NI_GET_VARIABLE: {
        NVar *x = va_arg(ap, NVar *); int *t = va_arg(ap, int *); char **s = va_arg(ap, char **); double *n = va_arg(ap, double *);
        res = n_get(x, t, s, n); break; }
    case NI_SET_CLASS_MEMBER: {
        void *o = va_arg(ap, void *); const char *nm = va_arg(ap, const char *); int t = va_arg(ap, int); const char *s = va_arg(ap, const char *); double n = va_arg(ap, double);
        res = n_cset(o, nm, t, s, n); break; }
    case NI_GET_CLASS_MEMBER: {
        void *o = va_arg(ap, void *); const char *nm = va_arg(ap, const char *); int *t = va_arg(ap, int *); char **s = va_arg(ap, char **); double *n = va_arg(ap, double *);
        res = n_cget(o, nm, t, s, n); break; }
    case NI_GET_CLASS_VARIABLE: {
        NVar *x = va_arg(ap, NVar *); const char *nm = va_arg(ap, const char *); void **out = va_arg(ap, void **);
        V *s = x ? n_slot(x) : NULL; V *m = (s && s->t == T_O) ? n_member(s->u.p, nm) : NULL;
        if (!s || s->t != T_O) { res = N_INVALID; break; }
        if (m) /* no such member: *out is left unchanged, as in the interpreter */
            *out = n_extvar(m, *s);
        break; }
    case NI_CREATE_VARIABLE: { NVar **out = va_arg(ap, NVar **); *out = n_newvar(); break; }
    case NI_CREATE_VARIABLE_2: { (void)va_arg(ap, void *); { NVar **out = va_arg(ap, NVar **); *out = n_newvar(); } break; }
    case NI_FREE_VARIABLE: { NVar *x = va_arg(ap, NVar *); if (!x) res = N_INVALID; else n_freevar(x); break; }
    case NI_FREE_VARIABLE_REFERENCE: { NVar *x = va_arg(ap, NVar *); if (!x) res = N_INVALID; break; }
    case NI_LOCK_VARIABLE: { NVar *x = va_arg(ap, NVar *); if (!x) res = N_INVALID; else x->links++; break; }
    case NI_CREATE_ARRAY: {
        NVar *x = va_arg(ap, NVar *);
        if (!x) { res = N_INVALID; break; }
        { V *s = n_slot(x); V old = *s; *s = arr_lit(); dec(old); x->dirty = 1; }
        break; }
    case NI_CREATE_ARRAY_2: {
        NVar *x; (void)va_arg(ap, void *); x = va_arg(ap, NVar *);
        if (!x) { res = N_INVALID; break; }
        { V *s = n_slot(x); V old = *s; *s = arr_lit(); dec(old); x->dirty = 1; }
        break; }
    case NI_GET_ARRAY_COUNT: { Arr *a = n_arr(va_arg(ap, NVar *)); res = a ? (int)a->n : N_INVALID; break; }
    case NI_GET_ARRAY_ELEMENT: {
        Arr *a = n_arr(va_arg(ap, NVar *)); int i = va_arg(ap, int);
        int *t = va_arg(ap, int *); char **s = va_arg(ap, char **); double *n = va_arg(ap, double *);
        if (!a) { res = N_INVALID; break; }
        if (i < 0 || i >= a->n) { *t = NT_NUMBER; *s = 0; *n = 0; } else n_vget(&a->v[i], t, s, n);
        break; }
    case NI_GET_ARRAY_ELEMENT_BY_KEY: {
        Arr *a = n_arr(va_arg(ap, NVar *)); const char *k = va_arg(ap, const char *);
        int *t = va_arg(ap, int *); char **s = va_arg(ap, char **); double *n = va_arg(ap, double *);
        long i;
        if (!a) { res = N_INVALID; break; }
        i = n_findkey(a, k, 0);
        if (i < 0) { *t = NT_NUMBER; *s = 0; *n = 0; } else n_vget(&a->v[i], t, s, n);
        break; }
    case NI_SET_ARRAY_ELEMENT: {
        Arr *a = n_arr(va_arg(ap, NVar *)); int i = va_arg(ap, int);
        int t = va_arg(ap, int); const char *s = va_arg(ap, const char *); double n = va_arg(ap, double);
        if (!a || i < 0) { res = N_INVALID; break; }
        n_ensure(a, i); n_vset(&a->v[i], t, s, n); if (a->hb) a->hb[i] = 0; break; }
    case NI_SET_ARRAY_ELEMENT_BY_KEY: {
        Arr *a = n_arr(va_arg(ap, NVar *)); const char *k = va_arg(ap, const char *);
        int t = va_arg(ap, int); const char *s = va_arg(ap, const char *); double n = va_arg(ap, double);
        long i;
        if (!a) { res = N_INVALID; break; }
        i = n_findkey(a, k, 1); n_vset(&a->v[i], t, s, n); break; }
    case NI_ARRAY_VARIABLE: {
        Arr *a = n_arr(va_arg(ap, NVar *)); int i = va_arg(ap, int); NVar **out = va_arg(ap, NVar **);
        if (!a || i < 0) { res = N_INVALID; break; }
        /* like the interpreter, asking for the variable of an element that was never set creates it (so the serializers write it, as 0) */
        n_ensure(a, i); *out = n_alias(a, i); break; }
    case NI_ARRAY_VARIABLE_BY_KEY: {
        Arr *a = n_arr(va_arg(ap, NVar *)); const char *k = va_arg(ap, const char *); NVar **out = va_arg(ap, NVar **);
        if (!a) { res = N_INVALID; break; }
        *out = n_alias(a, n_findkey(a, k, 1)); break; }
    case NI_GET_ARRAY_KEY: {
        Arr *a = n_arr(va_arg(ap, NVar *)); int i = va_arg(ap, int); const char **key = va_arg(ap, const char **);
        if (!a || i < 0 || i >= a->n) { res = N_INVALID; break; }
        *key = a->k[i] ? a->k[i]->d : ""; break; }
    case NI_GET_ARRAY_INDEX: {
        Arr *a = n_arr(va_arg(ap, NVar *)); const char *k = va_arg(ap, const char *); int *out = va_arg(ap, int *);
        if (!a) { res = N_INVALID; break; }
        *out = (int)n_findkey(a, k, 0); break; }
    case NI_ARRAY_KEYS: { /* char *keys[count]: the key of every element, or NULL for an element without a key */
        Arr *a = n_arr(va_arg(ap, NVar *)); const char **keys = va_arg(ap, const char **); int cnt = va_arg(ap, int), i;
        if (!a || !keys || cnt <= 0) { res = N_INVALID; break; }
        for (i = 0; i < cnt; i++) keys[i] = (i < a->n && a->k && a->k[i]) ? a->k[i]->d : 0;
        break; }
    case NI_ARRAY_ELEMENT_IS_SET: {
        Arr *a = n_arr(va_arg(ap, NVar *)); int i = va_arg(ap, int); const char *k = va_arg(ap, const char *);
        if (!a) { res = N_INVALID; break; }
        res = (i >= 0) ? (i < a->n && !arr_hole(a, i)) : (n_findkey(a, k, 0) >= 0); break; }
    case NI_CREATE_OBJECT: {
        NVar *x; const char *cn; int i;
        (void)va_arg(ap, void *); x = va_arg(ap, NVar *); cn = va_arg(ap, const char *);
        res = N_INVALID;
        if (!x) break;
        for (i = 0; i < n_ncls; i++)
            if (!strcmp(n_cls[i].name, cn)) { V o = n_cls[i].ctor(0, NULL); V *s = n_slot(x); V old = *s; *s = o; dec(old); x->dirty = 1; res = 0; break; }
        break; }
    case NI_DEFINE_CONSTANT: {
        const char *nm, *val; (void)va_arg(ap, void *); nm = va_arg(ap, const char *); val = va_arg(ap, const char *);
        if (!nm || !val) { res = N_INVALID; break; }
        n_defconst(nm, val); break; }
    case NI_NEW_BUFFER: {
        int size = va_arg(ap, int); char **out = va_arg(ap, char **);
        *out = size > 0 ? (char *)malloc((size_t)size + 1) : NULL;
        if (*out) (*out)[size] = 0; else if (size > 0) res = -30;
        break; }
    case NI_DELETE_BUFFER: { void *p = va_arg(ap, void *); free(p); break; }
    case NI_MALLOC: {
        int size; void **out; (void)va_arg(ap, void *); size = va_arg(ap, int); out = va_arg(ap, void **);
        *out = size > 0 ? malloc((size_t)size) : NULL; if (size > 0 && !*out) res = -30; break; }
    case NI_REALLOC: {
        int size; void **p; (void)va_arg(ap, void *); size = va_arg(ap, int); p = va_arg(ap, void **);
        if (size > 0) { void *r = realloc(*p, (size_t)size); if (r) *p = r; else { free(*p); *p = NULL; res = -30; } }
        else { free(*p); *p = NULL; }
        break; }
    case NI_FREE: { void *p; (void)va_arg(ap, void *); p = va_arg(ap, void *); free(p); break; }
    case NI_PRINT: { const char *w; int len; (void)va_arg(ap, void *); w = va_arg(ap, const char *); len = va_arg(ap, int); if (w && len > 0) fwrite(w, 1, (size_t)len, stdout); break; }
    case NI_CLI_ARGUMENTS: { intptr_t *argc = va_arg(ap, intptr_t *); char ***argv = va_arg(ap, char ***); *argc = g_argc; *argv = g_argv; break; }
    case NI_GET_THREAD_DATA: { void **d = va_arg(ap, void **); *d = n_tdata; break; }
    case NI_SET_THREAD_DATA: { n_tdata = va_arg(ap, void *); break; }
    case NI_FILENAME: { char **s; (void)va_arg(ap, void *); s = va_arg(ap, char **); if (s) *s = (char *)n_argv0; break; }
    case NI_IS_SANDBOX: res = n_wctx(va_arg(ap, void *))->sandbox; break;
    case NI_SET_SANDBOX: n_wctx(va_arg(ap, void *))->sandbox = 1; break;
    case NI_CREATE_OBJECT_NOCONSTRUCTOR: {
        NVar *x; const NClassReg *r;
        (void)va_arg(ap, void *); x = va_arg(ap, NVar *); r = x ? n_findcls(va_arg(ap, const char *)) : NULL;
        if (!x || !r || !r->alloc) { res = N_INVALID; break; }
        { V o = r->alloc(); V *s = n_slot(x); V old = *s; *s = o; dec(old); x->dirty = 1; }
        break; }
    case NI_CREATE_OBJECT_2: case NI_CREATE_OBJECT_3: {
        NVar *x, **cx; const NClassReg *r; V av[64]; int ac = 0, ix; const int *pi = NULL;
        { WCtx *w = n_wctx(va_arg(ap, void *)); if (w != &n_main && n_cur != w) { n_cur = w; g_worker_exit = n_worker_exit; } }
        x = va_arg(ap, NVar *); r = n_findcls(va_arg(ap, const char *)); cx = va_arg(ap, NVar **);
        if (type == NI_CREATE_OBJECT_3) pi = va_arg(ap, const int *);
        if (!x || !r) { res = N_INVALID; break; }
        for (;;) {
            ix = pi ? pi[ac] : va_arg(ap, int);
            if (ix < 0 || ac >= 64) break;
            av[ac++] = inc(*n_slot(cx[ix - 1]));
        }
        { V o = r->ctor(ac, av); V *s = n_slot(x); V old = *s; *s = o; dec(old); x->dirty = 1; }
        break; }
    case NI_GET_SERIAL_CLASS: case NI_GET_SERIAL_CLASS_NO_DEFAULTS: {
        void *o = va_arg(ap, void *); int mx = va_arg(ap, int); char **cn = va_arg(ap, char **); char **mem = va_arg(ap, char **);
        unsigned char *fl = va_arg(ap, unsigned char *); char *ac = va_arg(ap, char *); char *ty = va_arg(ap, char *); char **sz = va_arg(ap, char **);
        double *nd = va_arg(ap, double *); void **cd = va_arg(ap, void **); void **vd = va_arg(ap, void **);
        res = n_serial(o, mx, cn, mem, fl, ac, ty, sz, nd, cd, vd); break; }
    case NI_GET_MEMBER_FROM_ID: case NI_GET_RELOC_MEMBER_FROM_ID: {
        void *o = va_arg(ap, void *); intptr_t id = va_arg(ap, intptr_t); char **out = va_arg(ap, char **);
        const char *nm = NULL;
        if (!o || id < 0) { res = N_CANNOT; break; }
        if (type == NI_GET_MEMBER_FROM_ID) { if (id > 0 && id <= g_nmnames) nm = g_mnames[id - 1]; }
        else if (id > 0 && id <= n_nfid) nm = n_fidn[id - 1];
        if (nm) *out = (char *)nm; else res = -30;
        break; }
    case NI_HAS_MEMBER: { void *o = va_arg(ap, void *); const char *nm = va_arg(ap, const char *); res = o ? n_hasmember(o, nm) : N_CANNOT; break; }
    case NI_MEMBER_NAME: { int id; char **out; (void)va_arg(ap, void *); id = va_arg(ap, int); out = va_arg(ap, char **);
        if (out) *out = 0;
        if (out && id > 0 && id <= n_nfid) *out = (char *)n_fidn[id - 1]; else res = N_INVALID; break; }
    case NI_CLASS_NAME: { int id; char **out; (void)va_arg(ap, void *); id = va_arg(ap, int); out = va_arg(ap, char **);
        if (out) *out = 0;
        if (out && id > 0 && id <= n_ncls) *out = (char *)n_cls[id - 1].name; else res = N_INVALID; break; }
    case NI_MEMBER_INFO: {
        NVar *x = va_arg(ap, NVar *); const char *nm = va_arg(ap, const char *); char **mdef = va_arg(ap, char **);
        int *ty = va_arg(ap, int *), *mset = va_arg(ap, int *), *mget = va_arg(ap, int *), *macc = va_arg(ap, int *);
        V *sl = x ? n_slot(x) : NULL; Obj *o = NULL; int fid, i, found = 0;
        if (mdef) *mdef = 0; if (ty) *ty = -1; if (mset) *mset = -1; if (mget) *mget = -1; if (macc) *macc = -1;
        if (sl && sl->t == T_O) o = (Obj *)sl->u.p; else if (sl && sl->t == T_D && ((Del *)sl->u.p)->self.t == T_O) o = (Obj *)((Del *)sl->u.p)->self.u.p;
        if (!o || !nm) { res = N_INVALID; break; }
        fid = n_fidof(nm);
        if (fid >= 0 && o->cls->fmap[fid] >= 0) { found = 1; if (ty) *ty = 0; }
        else if (fid >= 0 && ((o->cls->pget && o->cls->pget[fid]) || (o->cls->pset && o->cls->pset[fid]) || (o->cls->pgs && o->cls->pgs[fid] >= 0))) { found = 1; if (ty) *ty = 0; if (mget) *mget = (o->cls->pget && o->cls->pget[fid]) || (o->cls->pgs && o->cls->pgs[fid] >= 0); if (mset) *mset = o->cls->pset && o->cls->pset[fid]; }
        else for (i = 0; i < g_nmnames; i++) if (!strcmp(g_mnames[i], nm) && o->cls->mtab[i]) { found = 1; if (ty) *ty = strncmp(nm, "__op_", 5) ? 1 : 0x11; break; }
        if (!found) { res = N_INVALID; break; }
        if (mdef) *mdef = (char *)o->cls->name;
        if (macc) *macc = 1;
        break; }
    case NI_CALL_DELEGATE: case NI_CALL_DELEGATE_THREAD: case NI_CALL_DELEGATE_THREAD_SAFE: case NI_CALL_DELEGATE_THREAD_SPINLOCK: {
        NVar *t = va_arg(ap, NVar *); NVar **rv = va_arg(ap, NVar **); NVar **ev = va_arg(ap, NVar **); int *spin = NULL;
        V *sl = t ? n_slot(t) : NULL; V av[64]; int np, i, thrown = 0; V exc = mk(0), r;
        if (type == NI_CALL_DELEGATE_THREAD_SPINLOCK) spin = va_arg(ap, int *);
        if (!sl || sl->t != T_D) { if (spin) *spin = 0; res = N_INVALID; break; }
        np = va_arg(ap, int);
        if (np == -1) {
            NVar **l = va_arg(ap, NVar **); np = 0;
            while (l[np] && np < 64) { av[np] = inc(*n_slot(l[np])); np++; }
        } else {
            if (np > 64) np = 64;
            for (i = 0; i < np; i++) {
                int pt = va_arg(ap, int);
                if (pt == NT_UNDEF) { NVar *x = va_arg(ap, NVar *); av[i] = inc(*n_slot(x)); }
                else { const char *str = va_arg(ap, const char *); double nr = va_arg(ap, double); V tv = mk(0); n_vset(&tv, pt, str, nr); av[i] = tv; }
            }
        }
        r = n_calldel(*sl, np, av, &exc, &thrown);
        if (rv) { NVar *c = n_newvar(); c->own = r; *rv = c; } else dec(r);
        if (ev) { if (thrown) { NVar *c = n_newvar(); c->own = exc; *ev = c; } else *ev = NULL; } else if (thrown) dec(exc);
        if (spin) *spin = 0;
        break; }
    case NI_COUNT_DELEGATE_PARAMS: case NI_COUNT_DELEGATE_PARAMS2: {
        NVar *t = va_arg(ap, NVar *); int *pp = NULL, *pm = NULL; V *sl = t ? n_slot(t) : NULL; const NMPar *mp;
        if (type == NI_COUNT_DELEGATE_PARAMS2) { pp = va_arg(ap, int *); pm = va_arg(ap, int *); }
        if (!sl || sl->t != T_D) { res = N_INVALID; break; }
        mp = n_parinfo(((Del *)sl->u.p)->fn);
        if (!mp) { res = -30; break; }
        if (pp) { *pp = mp->np; *pm = mp->nmin; } else res = mp->np;
        break; }
    case NI_GET_DELEGATE_NAMES: {
        NVar *t = va_arg(ap, NVar *); char **cn = va_arg(ap, char **), **mn = va_arg(ap, char **); V *sl = t ? n_slot(t) : NULL; int mid;
        if (!sl || sl->t != T_D) { res = N_INVALID; break; }
        mid = n_delmid((Del *)sl->u.p);
        if (mid < 0) { res = -30; break; }
        if (cn) *cn = (char *)((Obj *)((Del *)sl->u.p)->self.u.p)->cls->name;
        if (mn) *mn = (char *)g_mnames[mid];
        break; }
    case NI_CREATE_DELEGATE: {
        NVar *t = va_arg(ap, NVar *), *d = va_arg(ap, NVar *); const char *nm = va_arg(ap, const char *); V *sl = t ? n_slot(t) : NULL; Obj *o = NULL; int i; res = N_INVALID;
        if (sl && sl->t == T_O) o = (Obj *)sl->u.p; else if (sl && sl->t == T_D && ((Del *)sl->u.p)->self.t == T_O) o = (Obj *)((Del *)sl->u.p)->self.u.p;
        if (!o || !d || !nm) break;
        for (i = 0; i < g_nmnames; i++) if (!strcmp(g_mnames[i], nm) && o->cls->mtab[i]) {
            V nv = mkdel(mkp(T_O, o), o->cls->mtab[i]); V *s = n_slot(d); V old = *s; *s = nv; dec(old); d->dirty = 1; res = 0; break; }
        break; }
    case NI_ARRAY_DELETE: {
        Arr *a = n_arr(va_arg(ap, NVar *)); int idx = va_arg(ap, int); const char *key = va_arg(ap, const char *); long i;
        if (!a) { res = N_INVALID; break; }
        i = idx >= 0 ? (idx < a->n ? idx : -1) : (key ? n_findkey(a, key, 0) : -1);
        if (i < 0) { res = -30; break; }
        { V old = a->v[i]; Str *ok = a->k[i]; long j; arr_noindex(a); if (a->hb) { for (j = i; j + 1 < a->n; j++) a->hb[j] = a->hb[j + 1]; a->hb[a->n - 1] = 0; } for (j = i; j + 1 < a->n; j++) { a->v[j] = a->v[j + 1]; a->k[j] = a->k[j + 1]; } a->n--; dec(old); if (ok) dec(VS(ok)); }
        break; }
    case NI_SORT_ARRAY_BY_KEYS: {
        Arr *a = va_arg(ap, Arr *); Arr **out = va_arg(ap, Arr **); long i, j; Arr *r; long *ord; if (a) arr_full(a);
        if (!a || !out) { res = N_INVALID; break; }
        r = arr_new(); r->rc = 0; ord = (long *)malloc((a->n ? a->n : 1) * sizeof(long));
        for (i = 0; i < a->n; i++) {
            long p = i; const char *ki = a->k[i] ? a->k[i]->d : "";
            while (p > 0 && strcmp(a->k[ord[p - 1]] ? a->k[ord[p - 1]]->d : "", ki) > 0) { ord[p] = ord[p - 1]; p--; }
            ord[p] = i;
        }
        for (j = 0; j < a->n; j++) { Str *k = a->k[ord[j]]; if (arr_hole(a, ord[j])) { arr_push_hole(r); continue; } if (k) inc(VS(k)); arr_push(r, inc(a->v[ord[j]]), k); }
        free(ord); *out = r; break; }
    case NI_OBJECT_LINKS: { NVar *x = va_arg(ap, NVar *); V *sl = x ? n_slot(x) : NULL;
        if (!sl) { res = N_INVALID; break; }
        if (sl->t == T_O || sl->t == T_A || sl->t == T_D) res = *(int *)sl->u.p; break; }
    case NI_VAR_LINKS: { NVar *x = va_arg(ap, NVar *); if (x) res = x->links; break; }
    case NI_DYNAMIC_LOCK: { NVar *x = va_arg(ap, NVar *); V *sl = x ? n_slot(x) : NULL;
        if (sl && (sl->t == T_O || sl->t == T_A || sl->t == T_D)) inc(*sl); else res = N_INVALID; break; }
    case NI_DYNAMIC_UNLOCK: { NVar *x = va_arg(ap, NVar *); V *sl = x ? n_slot(x) : NULL;
        if (sl && (sl->t == T_O || sl->t == T_A || sl->t == T_D)) dec(*sl); else res = N_INVALID; break; }
    case NI_GET_KEYS: { char **a, **b, **c; (void)va_arg(ap, void *); a = va_arg(ap, char **); b = va_arg(ap, char **); c = va_arg(ap, char **);
        if (a) *a = 0; if (b) *b = 0; if (c) *c = 0; break; }
    case NI_GET_USERDATA: { void **d; (void)va_arg(ap, void *); d = va_arg(ap, void **); if (d) *d = 0; break; }
    case NI_GETID: res = (int)++n_idgen; break;
    case NI_GETGLOBALS: { Arr **out; WCtx *w = n_wctx(va_arg(ap, void *)); out = va_arg(ap, Arr **);
        if (!w->globals) { w->globals = arr_new(); w->globals->rc = 2; }
        if (out) *out = w->globals; else res = N_INVALID; break; }
    case NI_GETPROTODATA: { int pos; void **d; WCtx *w = n_wctx(va_arg(ap, void *)); pos = va_arg(ap, int); d = va_arg(ap, void **);
        if (d && pos >= 0 && pos < 255) *d = w->pdata[pos].data; else res = N_INVALID; break; }
    case NI_SETPROTODATA: { int pos; void *d; void (*f)(void *); WCtx *w = n_wctx(va_arg(ap, void *)); pos = va_arg(ap, int); d = va_arg(ap, void *); f = va_arg(ap, void (*)(void *));
        if (d && pos >= 0 && pos < 255) { w->pdata[pos].data = d; w->pdata[pos].destroy = f; } else res = N_INVALID; break; }
    case NI_GET_CALLSTACK: {
        char **buf; int maxl, i; RBuf b = { 0, 0, 0 };
        (void)va_arg(ap, void *); buf = va_arg(ap, char **); maxl = va_arg(ap, int);
        res = N_INVALID;
        if (!buf || maxl <= 2) break;
        for (i = g_sp - 1; i >= 0; i--) { char ln[32]; rb_cs(&b, g_stk[i].name); rb_cs(&b, ":"); sprintf(ln, "%d\n", i == g_sp - 1 ? 0 : g_stk[i].line); rb_cs(&b, ln); }
        { size_t l = b.n, m = (size_t)maxl - 1; if (l < m) m = l; if (b.p) memcpy(*buf, b.p, m); (*buf)[m] = 0; res = (int)l; free(b.p); }
        break; }
    case NI_GET_APPLICATION_INFO: break;
    case NI_MULTITHREADED: res = 0; break;
    case NI_CHECK_REACHABILITY: case NI_PROFILER: case NI_SETSENDMESSAGEFUNCTION: break;
    case NI_PROFILE_MEMORY: { NVar *x; (void)va_arg(ap, void *); x = va_arg(ap, NVar *);
        if (!x) { res = N_INVALID; break; }
        { V *s = n_slot(x); V old = *s; *s = arr_lit(); dec(old); x->dirty = 1; } break; }
    case NI_BYTECODE_FREE: { void *c = va_arg(ap, void *); void *d = va_arg(ap, void *); free(c); free(d); break; }
    case NI_ENSURE_STRING_BUFFER: break;   /* strings are always heap buffers of their exact length: nothing to do */
    case NI_RESIZE_STRING: { NVar *x = va_arg(ap, NVar *); intptr_t len = va_arg(ap, intptr_t); V *sl = x ? n_slot(x) : NULL;
        if (!sl || sl->t != T_S || len < 0 || (size_t)len > ((Str *)sl->u.p)->len) { res = N_INVALID; break; }
        ((Str *)sl->u.p)->len = (size_t)len; ((Str *)sl->u.p)->d[len] = 0; break; }
    case NI_REUSE_STRING: { NVar *x = va_arg(ap, NVar *); char **out = va_arg(ap, char **); V *sl = x ? n_slot(x) : NULL;
        if (!sl || !out || sl->t != T_S) { res = N_INVALID; break; }
        { Str *st = (Str *)sl->u.p; if (st->len) { char *c = (char *)malloc(st->len + 1); memcpy(c, st->d, st->len + 1); *out = c; } else *out = NULL; } /* a copy: strings are immutable shared buffers here */
        break; }

    case NI_CREATE_WORKER: { WCtx **out; (void)va_arg(ap, void *); out = va_arg(ap, WCtx **);
        if (!out) { res = N_INVALID; break; }
        *out = (WCtx *)calloc(1, sizeof(WCtx)); if (!*out) { res = N_INVALID; break; }
        (*out)->magic = N_WMAGIC; (*out)->sandbox = n_main.sandbox; break; }
    case NI_FREE_WORKER: { WCtx *w = (WCtx *)va_arg(ap, void *); int i;
        if (!w || w->magic != N_WMAGIC || w == &n_main) { res = N_INVALID; break; }
        for (i = 0; i < 255; i++) if (w->pdata[i].data && w->pdata[i].destroy) w->pdata[i].destroy(w->pdata[i].data);
        w->magic = 0; if (w->globals) dec(mkp(T_A, w->globals)); free(w); break; }
    case NI_WORKER_ERRORS: { char *buf; (void)va_arg(ap, void *); (void)va_arg(ap, int); buf = va_arg(ap, char *); if (buf) buf[0] = 0; res = 0; break; }
    case NI_CREATE_INDEPENDENT_WORKER: { char *eb; (void)va_arg(ap, void *); (void)va_arg(ap, void *); (void)va_arg(ap, char *); eb = va_arg(ap, char *);
        if (eb) snprintf(eb, 8192, "a worker started from a file is not supported by a compiled program"); res = N_CANNOT; break; }
    default: res = N_CANNOT; break; /* delegates, workers, green threads, classes defined by modules, ... */
    }
    va_end(ap);
    return res;
}

/* ---- loading ---- */
GV(char n_realerr[512], ); /* first error that is not a plain "file not found" */
static void *n_open(const char *p) {
#ifdef _WIN32
    void *h = (void *)LoadLibraryA(p);
    if (!h) { unsigned long e = GetLastError(); if (e != 126 && e != 2 && e != 3 && !n_realerr[0]) snprintf(n_realerr, sizeof n_realerr, "Windows error %lu%s", e, e == 193 ? " (not a valid module for this architecture)" : ""); }
#else
    void *h = dlopen(p, RTLD_LAZY);
    if (!h) {
        const char *e = dlerror(); size_t l = strlen(p);
        if (e && !(!strncmp(e, p, l) && !strncmp(e + l, ": cannot open shared object file", 32)) && !n_realerr[0]) snprintf(n_realerr, sizeof n_realerr, "%s", e);
    }
#endif
    return h;
}
static void *n_try_open(const char *dir, size_t dl, const char *name) {
    size_t l = dl + strlen(name) + 16; char *p = (char *)malloc(l); void *h;
#ifdef _WIN32
    const char *ext = ".dll";
#else
    const char *ext = ".so";
#endif
    if (dl) memcpy(p, dir, dl);
    if (dl && p[dl - 1] != '/' && p[dl - 1] != '\\') p[dl++] = '/';
    strcpy(p + dl, name); strcat(p, ext);
    h = n_open(p); free(p); return h;
}
static void *n_open_in_path(const char *list, const char *name) {
    while (list && *list) {
        const char *e = list; void *h;
#ifdef _WIN32
        while (*e && *e != ';') e++;
#else
        while (*e && *e != ':') e++;
#endif
        if (e > list) { h = n_try_open(list, (size_t)(e - list), name); if (h) return h; }
        list = *e ? e + 1 : e;
    }
    return NULL;
}
static void n_load(const char *name, int optional) {
    void *h = NULL; NInitFn init; const char *env = getenv("CONCEPT_MODULE_PATH"); char *dir0 = NULL; void *r;
    if (env) h = n_open_in_path(env, name);
    if (!h) h = n_open_in_path(n_modpath, name);
    if (!h && n_argv0 && *n_argv0) { /* next to the executable */
        const char *s = n_argv0, *q; size_t l = 0;
        for (q = s; *q; q++) if (*q == '/' || *q == '\\') l = (size_t)(q - s) + 1;
        if (l) { dir0 = (char *)malloc(l + 1); memcpy(dir0, s, l); dir0[l] = 0; h = n_try_open(dir0, l, name); free(dir0); }
    }
    if (!h) h = n_open_in_path(".", name);
    if (!h) h = n_open_in_path("./lib", name);
    if (!h) h = n_try_open("", 0, name); /* the system search path (LD_LIBRARY_PATH, PATH, ...) */
    if (!h) {
        if (optional) return;
        rt_errf("cannot load module '%s'%s%s", name, n_realerr[0] ? ": " : "", n_realerr);
    }
    n_mods = (NMod *)realloc(n_mods, (n_nmods + 1) * sizeof(NMod));
    n_mods[n_nmods].h = h; n_mods[n_nmods].name = n_dup(name); n_nmods++;
    init = (NInitFn)N_SYM(h, "__CONCEPT_MEMORY_MANAGEMENT_CreateContext");
    if (!init) init = (NInitFn)N_SYM(h, "___CONCEPT_MEMORY_MANAGEMENT_CreateContext");
    if (init) {
        r = init((long)(intptr_t)h, (void *)&n_main, n_invoke);
        if (r) rt_errf("module '%s': %s", name, (const char *)r);
    }
}
static void n_done(void) {
    int i;
    for (i = 0; i < 255; i++) if (n_main.pdata[i].data && n_main.pdata[i].destroy) n_main.pdata[i].destroy(n_main.pdata[i].data);
    for (i = n_nmods - 1; i >= 0; i--) {
        NInitFn d = (NInitFn)N_SYM(n_mods[i].h, "__CONCEPT_MEMORY_MANAGEMENT_DestroyContext");
        if (!d) d = (NInitFn)N_SYM(n_mods[i].h, "___CONCEPT_MEMORY_MANAGEMENT_DestroyContext");
        if (d) d((long)(intptr_t)n_mods[i].h, (void *)&n_main, n_invoke);
    }
}
static void n_init(const char *argv0, const char *modpath, const char *const *fidn, int nfid, const NClassReg *cls, int ncls, const NMPar *mpar, int nmpar) {
    n_mpar = mpar; n_nmpar = nmpar;
    n_argv0 = argv0 ? argv0 : ""; n_modpath = modpath ? modpath : ""; n_fidn = fidn; n_nfid = nfid; n_cls = cls; n_ncls = ncls;
}
static NFn n_find(const char *name) {
    int i; size_t l = strlen(name); char *a = (char *)malloc(l + 16), *b = (char *)malloc(l + 16); NFn f = NULL;
    strcpy(a, "CONCEPT_"); strcat(a, name); strcpy(b, "CONCEPT__"); strcat(b, name);
    for (i = 0; i < n_nmods && !f; i++) {
        f = (NFn)N_SYM(n_mods[i].h, a);
        if (!f) f = (NFn)N_SYM(n_mods[i].h, b);
    }
    free(a); free(b); return f;
}

/* ---- the call: proxy between our values and the module ABI ----
 * argv[i] are owned values. Arguments the module assigns to (output parameters)
 * are replaced in argv[] and flagged in *dm so the caller can store them back. */
static V rt_ncall(const char *name, void **cache, int argc, V *argv, unsigned *dm) {
    /* the cells are heap allocated: a module may lock a variable (INVOKE_LOCK_VARIABLE) and keep it after the call */
    NFn fn = (NFn)*cache; NVar *cbuf[8], **cell = cbuf; int idxbuf[8], *idx = idxbuf;
    NVar *res; NParams pl; void *err; V out; int i, mark;
    if (!fn) {
        fn = n_find(name);
        if (!fn) rt_errf("undefined function '%s' (it is not exported by any imported module)", name);
        *cache = (void *)fn;
    }
    if (argc > 8) { cell = (NVar **)malloc(argc * sizeof(NVar *)); idx = (int *)malloc(argc * sizeof(int)); }
    for (i = 0; i < argc; i++) {
        cell[i] = (NVar *)calloc(1, sizeof(NVar)); if (!cell[i]) rt_err("out of memory");
        cell[i]->own = inc(argv[i]); cell[i]->links = 1; idx[i] = i + 1;
    }
    res = n_newvar();
    pl.PARAM_INDEX = idx; pl.COUNT = argc; pl.PIF = n_cur;
    mark = n_nalias;
    err = fn(&pl, cell, res, n_set, n_get, 0, NULL, NULL, NULL, n_cset, n_cget, n_invoke);
    n_release_aliases(mark);
    *dm = 0;
    for (i = 0; i < argc; i++) {
        if (cell[i]->dirty && i < 32) { dec(argv[i]); argv[i] = inc(cell[i]->own); *dm |= 1u << i; }
        n_freevar(cell[i]); /* unless the module locked it: then the module owns it */
    }
    out = inc(res->own);
    n_freevar(res);
    if (argc > 8) { free(cell); free(idx); }
    if (err) rt_err((const char *)err);
    return out;
}
