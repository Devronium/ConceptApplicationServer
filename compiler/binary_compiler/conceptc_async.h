/* conceptc runtime: await / async (coroutines)
 *
 * Same behaviour as the Concept interpreter:
 *  - `await x` where x is an object of the class Promise suspends the running function (the whole
 *    function state is kept) and the call of that function returns the Promise that it waits for.
 *  - `await x` with any other value just gives the value.
 *  - __resolve(promise, value [, exception]) (called by Promise.con) resumes the function that waits for the
 *    promise: the await gives `value`, or throws `exception` at the await. The result of a resumed function is dropped,
 *    an exception that nobody catches is a runtime error ("Uncaught exception in Promise").
 * A function that contains await is a coroutine: it runs on its own stack. (Several functions waiting for the
 * same promise are all resumed, in the order in which they started to wait.)
 */
#ifdef _WIN32
#include <windows.h>
#else
#include <ucontext.h>
#endif

#include <stdint.h>
#if UINTPTR_MAX > 0xffffffffu
#define CO_STACK (1024 * 1024)
#else
#define CO_STACK (256 * 1024)
#endif

typedef struct Co {
#ifdef _WIN32
    void *fib, *callerfib;
#else
    ucontext_t ctx, caller;
#endif
    void *stack;
    V (*fn)(V, int, V *);
    V self; int argc; V *argv;
    V result, exc, awaited, wake; int wake_exc;
    int done, failed, firstrun;
    Frame *sv; int nsv, svcap, base;
    TryF *try_top;
    TryF *caller_try; int caller_sp;
} Co;
typedef struct CoWait { Obj *p; Co *c; } CoWait;
GV(TLS Co *co_cur, );
GV(TLS CoWait *co_waits, ); GV(TLS int co_nwaits, ); GV(TLS int co_cwaits, );

static void co_free(Co *c) {
#ifdef _WIN32
    if (c->fib) DeleteFiber(c->fib);
#else
    free(c->stack);
#endif
    dec(c->self); free(c->argv); free(c->sv); free(c);
}

/* runs (or continues) a coroutine until it suspends or ends */
static void co_switch_in(Co *c) {
    int i, delta; TryF *t; Co *prev = co_cur;
    c->caller_try = g_try; c->caller_sp = g_sp;
    delta = g_sp - c->base;
    c->base = g_sp;
    while (g_sp + c->nsv >= g_cap) rt_grow();
    for (i = 0; i < c->nsv; i++) g_stk[g_sp++] = c->sv[i];
    c->nsv = 0;
    for (t = c->try_top; t; t = t->prev) t->sp += delta;
    g_try = c->try_top;
    co_cur = c;
#ifdef _WIN32
    c->callerfib = GetCurrentFiber();
    SwitchToFiber(c->fib);
#else
    swapcontext(&c->caller, &c->ctx);
#endif
    co_cur = prev;
    g_try = c->caller_try; g_sp = c->caller_sp;
}
/* from inside the coroutine: back to whoever started/resumed it */
static void co_switch_out(Co *c) {
    int n = g_sp - c->base;
    if (n > c->svcap) { c->svcap = n + 16; c->sv = (Frame *)realloc(c->sv, (size_t)c->svcap * sizeof(Frame)); }
    if (n > 0) memcpy(c->sv, &g_stk[c->base], (size_t)n * sizeof(Frame));
    c->nsv = n; c->try_top = g_try; g_sp = c->base;
#ifdef _WIN32
    SwitchToFiber(c->callerfib);
#else
    swapcontext(&c->ctx, &c->caller);
#endif
}

static void co_body(Co *c) {
    TryF tf; tf.prev = NULL; tf.sp = g_sp; tf.rd = g_rdepth; g_try = &tf;
    if (!setjmp(tf.jb)) { c->result = c->fn(c->self, c->argc, c->argv); }
    else { c->failed = 1; c->exc = g_exc; g_exc = mk(0.0); }
    g_try = NULL;
    c->done = 1;
}
#ifdef _WIN32
static VOID CALLBACK co_fiber(LPVOID p) { Co *c = (Co *)p; co_body(c); SwitchToFiber(c->callerfib); }
#else
static void co_entry(void) {
    Co *c = co_cur; co_body(c);
    setcontext(&c->caller);
}
#endif

/* calls fn(self, argc, argv) as a coroutine: the result of the call, or the promise that it waits for */
static V co_run(V (*fn)(V, int, V *), V self, int argc, V *argv) {
    Co *c = (Co *)calloc(1, sizeof(Co)); int i;
    if (!c) rt_err("out of memory");
    c->fn = fn; c->self = inc(self); c->argc = argc; c->firstrun = 1; c->base = g_sp;
    c->argv = (V *)malloc((argc ? argc : 1) * sizeof(V));
    if (!c->argv) rt_err("out of memory");
    for (i = 0; i < argc; i++) c->argv[i] = argv[i];
#ifdef _WIN32
    { static TLS int is_fiber; if (!is_fiber) { ConvertThreadToFiber(NULL); is_fiber = 1; } } /* (IsThreadAFiber needs _WIN32_WINNT >= 0x0600) */
    c->fib = CreateFiber(CO_STACK, co_fiber, c);
    if (!c->fib) rt_err("cannot create a coroutine");
#else
    c->stack = malloc(CO_STACK);
    if (!c->stack) rt_err("out of memory");
    getcontext(&c->ctx);
    c->ctx.uc_stack.ss_sp = c->stack; c->ctx.uc_stack.ss_size = CO_STACK; c->ctx.uc_link = NULL;
    makecontext(&c->ctx, co_entry, 0);
    /* co_entry reads co_cur: set by co_switch_in */
#endif
    co_switch_in(c);
    if (c->done) {
        V r = c->result;
        if (c->failed) { V e = c->exc; co_free(c); rt_throw(e); }
        co_free(c); return r;
    }
    c->firstrun = 0;
    { V p = c->awaited; c->awaited = mk(0.0); return p; }
}

/* await v: v is borrowed, the result is owned */
static V co_await(V v) {
    Co *c = co_cur; V r;
    if (v.t != T_O || strcmp(((Obj *)v.u.p)->cls->name, "Promise")) return inc(v);
    if (!c) rt_err("await can be used only in an async function");
    if (co_nwaits >= co_cwaits) { co_cwaits = co_cwaits ? co_cwaits * 2 : 16; co_waits = (CoWait *)realloc(co_waits, (size_t)co_cwaits * sizeof(CoWait)); }
    co_waits[co_nwaits].p = (Obj *)inc(v).u.p; co_waits[co_nwaits].c = c; co_nwaits++;
    c->awaited = inc(v); c->wake_exc = 0;
    co_switch_out(c);
    /* resumed by __resolve */
    r = c->wake; c->wake = mk(0.0);
    if (c->wake_exc) { c->wake_exc = 0; rt_throw(r); }
    return r;
}

static V bf0___resolve(int argc, V *argv) {
    Obj *p; int i;
    BF_NEED(2, "__resolve");
    if (argv[0].t != T_O) rt_err("__resolve: parameter 0 should be an object");
    p = (Obj *)argv[0].u.p;
    for (i = 0; i < co_nwaits; ) {
        Co *c; Obj *po;
        if (co_waits[i].p != p) { i++; continue; }
        c = co_waits[i].c; po = co_waits[i].p;
        memmove(&co_waits[i], &co_waits[i + 1], (size_t)(co_nwaits - i - 1) * sizeof(CoWait)); co_nwaits--;
        if (argc > 2) { c->wake = inc(argv[2]); c->wake_exc = 1; }
        else { c->wake = inc(argv[1]); c->wake_exc = 0; }
        dec(mkp(T_O, po));
        co_switch_in(c);
        if (c->done) {
            V r = c->result, e = c->exc; int failed = c->failed;
            co_free(c); dec(r);
            if (failed) {
                if (e.t == T_S) rt_errf("Uncaught exception in Promise: %s", ((Str *)e.u.p)->d);
                dec(e); rt_err("Uncaught exception in Promise");
            }
        }
        i = 0; /* the list may have changed while the function ran */
    }
    return mk(0.0);
}
BFW(__resolve)
