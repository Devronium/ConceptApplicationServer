//#define DEBUG
//#define TIMMING
#ifdef _WIN32
 #include <windows.h>
#endif
#include "ConceptPools.h"
#include "SHManager.h"
#include "AnsiString.h"
#include "PIFAlizator.h"
#include "library.h"
#include "Debugger.h"
#include "ConceptTypes.h"
#include "ConceptInterpreter.h"

#include <sys/types.h>
#include <sys/stat.h>
#ifdef _WIN32
 #include <io.h>

 #include <sys/utime.h>
#else
 #include <unistd.h>
 #include <utime.h>
#endif
#include <stdio.h>
#include <string>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#ifdef TIMMING
 #include <time.h>
#endif

#define COMPILER_COPYRIGHT    "Concept CLI/Compiler (Accelerator) version 5.0\n(c)2006-2026 Devronium Applications srl\n"

POOLED_IMPLEMENTATION(tsVariableDESCRIPTOR);
POOLED_IMPLEMENTATION(tsVariableDATA);
POOLED_IMPLEMENTATION(tsUndefinedMember)
POOLED_IMPLEMENTATION(tsAnalizerElement)
POOLED_IMPLEMENTATION(tsSHORT_AnalizerElement)
POOLED_IMPLEMENTATION(tsPartialAnalizerElement)
POOLED_IMPLEMENTATION(tsOptimizedElement)
POOLED_IMPLEMENTATION(tsParamList)

THREADED_FLAG NOTIFY_PARENT RemoteNotifyParent = 0;
THREADED_FLAG void *cache_buffer = 0;

int MarkRecursive(void *PIF, struct Array *arr, signed char reach_id_flag, signed char forced_flag);

struct Container {
    void *R1;
    void *R2;
    void *R3;
    char is_cgi;
};

static int last_result        = 0;
static int cached_direct_pipe = -1;

static int atoi_null(const char *str) {
    if ((!str) || (!str[0]))
        return 0;

    return atoi(str);
}

void *GetPOOLContext(void *refVAR) {
    if ((!refVAR) || (((VariableDATA *)refVAR)->flags < 0))
        return 0;

    VARPool *CURRENT = (VARPool *)((((uintptr_t)refVAR) - sizeof(VariableDATA) * (((VariableDATA *)refVAR)->flags) - POOL_OFFSET(VARPool, POOL)));
    if (CURRENT)
        return CURRENT->PIF;

    return 0;
}

void RemoveBlock(VARPool *CURRENT) {
    VARPool *PREV = (VARPool *)CURRENT->PREV;
    VARPool *NEXT = (VARPool *)CURRENT->NEXT;
    if (PREV)
        PREV->NEXT = NEXT;
    if (NEXT)
        NEXT->PREV = CURRENT->PREV;
    ((PIFAlizator *)CURRENT->PIF)->free_vars -= POOL_BLOCK_SIZE;
    if (((PIFAlizator *)CURRENT->PIF)->CACHEDPOOL == CURRENT)
        ((PIFAlizator *)CURRENT->PIF)->CACHEDPOOL = NULL;
    if (((PIFAlizator *)CURRENT->PIF)->POOL == CURRENT)
        ((PIFAlizator *)CURRENT->PIF)->POOL = NEXT;
    FAST_FREE(CURRENT->PIF, CURRENT);
}

void VarClean(PIFAlizator *pif, int max_iterations) {
    VARPool *CURRENT   = pif->POOL;
    if (!CURRENT)
        return;

    VARPool *NEXT      = (VARPool *)CURRENT->NEXT;
    int     iterations = 0;

    while (NEXT) {
        // skip first block
        CURRENT = NEXT;
        NEXT    = (VARPool *)CURRENT->NEXT;
        if (CURRENT->POOL_VARS == POOL_BLOCK_SIZE) {
            iterations = 0;
            RemoveBlock(CURRENT);
        } else
        if (max_iterations > 0) {
            iterations++;
            if (iterations == max_iterations)
                break;
        }
    }
}

void FreeMultipleVars(void **refVARs, int count) {
    VariableDATA **CONTEXT = (VariableDATA **)refVARs;
    VARPool      *CURRENT  = NULL;
    PIFAlizator  *pif      = NULL;

    for (int i = count - 1; i >= 0; i--) {
        VariableDATA *refVAR = CONTEXT[i];
        if ((refVAR) && (!refVAR->LINKS)) {
            if (refVAR->flags >= 0) {
                CURRENT = (VARPool *)(((uintptr_t)refVAR) - sizeof(VariableDATA) * (((VariableDATA *)refVAR)->flags) - POOL_OFFSET(VARPool, POOL));
                if (((VariableDATA *)refVAR)->flags < CURRENT->FIRST_VAR)
                    CURRENT->FIRST_VAR = ((VariableDATA *)refVAR)->flags;
                pif = (PIFAlizator *)CURRENT->PIF;
                pif->free_vars++;
                ((VariableDATA *)refVAR)->flags = -1;
                CURRENT->POOL_VARS++;
                if (CURRENT->POOL_VARS == POOL_BLOCK_SIZE) {
                    RemoveBlock(CURRENT);
                    CURRENT = NULL;
                }
            } else
            if (refVAR->flags == -2) {
                // module allocated!
                FAST_FREE(NULL, refVAR);
            }
        }
    }
}

void FreeVAR(void *refVAR) {
    if (!refVAR)
        return;

    if (((VariableDATA *)refVAR)->flags == -1)
        return;

    if (((VariableDATA *)refVAR)->flags == -2) {
        // not a pooled variable (module-created variable) for backwards compatibility
        FAST_FREE(NULL, refVAR);
        return;
    }

    VARPool *CURRENT = (VARPool *)(((uintptr_t)refVAR) - sizeof(VariableDATA) * (((VariableDATA *)refVAR)->flags) - POOL_OFFSET(VARPool, POOL));
    ((PIFAlizator *)CURRENT->PIF)->free_vars++;
    if (((VariableDATA *)refVAR)->flags < CURRENT->FIRST_VAR)
        CURRENT->FIRST_VAR = ((VariableDATA *)refVAR)->flags;
    ((VariableDATA *)refVAR)->flags = -1;
    CURRENT->POOL_VARS++;
    VARPool *PREV = (VARPool *)CURRENT->PREV;
    VARPool *NEXT = (VARPool *)CURRENT->NEXT;
    PIFAlizator *PIF = (PIFAlizator *)CURRENT->PIF;
    if (CURRENT->POOL_VARS == POOL_BLOCK_SIZE) /*&& (PREV))*/ {
        RemoveBlock(CURRENT);
    } else
    if ((PREV) && (NEXT)) {
        PIFAlizator *PIF = (PIFAlizator *)CURRENT->PIF;
        PREV->NEXT = NEXT;
        NEXT->PREV = PREV;

        CURRENT->PREV = NULL;
        CURRENT->NEXT = PIF->POOL;
        PIF->POOL->PREV = CURRENT;

        PIF->POOL = CURRENT;
    }
    //}
}

#if defined(__GNUC__) || defined(__clang__)
 #define POOL_LIKELY(x)   __builtin_expect(!!(x), 1)
 #define POOL_UNLIKELY(x) __builtin_expect(!!(x), 0)
#else
 #define POOL_LIKELY(x)   (x)
 #define POOL_UNLIKELY(x) (x)
#endif

// ---------------------------------------------------------------------------------------------
// Variable pool allocators - optimized (AllocVAR / AllocMultipleVars)
//  * "bump" state: every slot below FIRST_VAR is allocated and POOL_VARS counts the free ones, so
//    POOL_VARS == POOL_BLOCK_SIZE - FIRST_VAR means ALL slots from FIRST_VAR to the end are free.
//    That is the normal state with LIFO call frames (FreeMultipleVars lowers FIRST_VAR back), and
//    AllocMultipleVars then hands out a run of slots with no per-slot "is it free?" test.
//  * AllocMultipleVars serves the whole request from the cached pool when it fits (one inline
//    pass, counters updated once); fragmented pools use the scanning loop as before.
//  * AllocVAR hot path is inline and tiny; first pool / pool walk / new block are out of line.
//  * the slot after the one handed out is prefetched for writing.
// ---------------------------------------------------------------------------------------------
#ifndef POOL_NOINLINE
 #if defined(__GNUC__) || defined(__clang__)
  #define POOL_NOINLINE __attribute__((noinline))
  #define POOL_COLD     __attribute__((noinline, cold))
  #define POOL_PREFETCH_W(p) __builtin_prefetch((p), 1, 3)
 #elif defined(_MSC_VER)
  #define POOL_NOINLINE __declspec(noinline)
  #define POOL_COLD     __declspec(noinline)
  #define POOL_PREFETCH_W(p)
 #else
  #define POOL_NOINLINE
  #define POOL_COLD
  #define POOL_PREFETCH_W(p)
 #endif
#endif

// Takes one free slot from 'pool' (everything below FIRST_VAR is allocated). NULL if none found.
// Caller has checked POOL_VARS != 0 and updates free_vars / the cache.
static inline VariableDATA *varpool_take1(VARPool *pool) {
    int           i = pool->FIRST_VAR;
    VariableDATA *v = pool->POOL + i;
    for (; i < POOL_BLOCK_SIZE; i++, v++) {
        if (v->flags == -1) {
            v->flags = i;
            int left        = --pool->POOL_VARS;
            pool->FIRST_VAR = left ? i + 1 : POOL_BLOCK_SIZE;
            return v;
        }
    }
    return NULL;
}

// Takes up to 'want' free slots from 'pool' in one pass; counters of the pool are updated once.
// The caller updates free_vars. Returns how many were taken.
static inline int varpool_grab(VARPool *pool, void **context, int &offset, int want) {
    int avail = pool->POOL_VARS;
    int n     = avail < want ? avail : want;
    if (n <= 0)
        return 0;
    int           i   = pool->FIRST_VAR;
    VariableDATA  *v  = pool->POOL + i;
    void          **out = context + offset;
    if (avail == POOL_BLOCK_SIZE - i) {
        // bump: everything from FIRST_VAR on is free, no need to look at the slots
        for (int k = 0; k < n; k++) {
            v[k].flags = i + k;
            out[k]     = &v[k];
        }
        i += n;
    } else {
        int taken = 0;
        for (; (taken < n) && (i < POOL_BLOCK_SIZE); i++, v++) {
            if (v->flags == -1) {
                v->flags     = i;
                out[taken++] = v;
            }
        }
        n = taken;
        if (!n)
            return 0;
    }
    offset          += n;
    pool->POOL_VARS  = avail - n;
    pool->FIRST_VAR  = pool->POOL_VARS ? i : POOL_BLOCK_SIZE;
    return n;
}

// Fills context[offset...] with 'count' variables taken from the existing pools, starting at 'start'.
// If the walk runs off the end of the list it retries once from the head (up to 'start'), so free slots
// in front of the cache are reused instead of allocating a new block.
// Returns how many variables are still missing (0 = done). The cache is left on a pool that has room.
static POOL_NOINLINE int varpool_fill(PIFAlizator *P, VARPool *head, VARPool *start, void **context, int &offset, int count, int max_iter, int iter_free_limit) {
    if (!P->free_vars)
        return count;
    VARPool *stop       = NULL;
    VARPool *p          = start;
    int     iterations  = 0;
    for (int pass = 0; pass < 2; pass++) {
        while (p != stop) {
            int got = varpool_grab(p, context, offset, count);
            if (got) {
                P->free_vars -= got;
                count        -= got;
                iterations    = 0;
                if (!count) {
                    P->CACHEDPOOL = p->POOL_VARS ? p : (VARPool *)p->NEXT;
                    return 0;
                }
            }
            iterations++;
            if (P->free_vars < POOL_BLOCK_SIZE)
                return count;
            // memory is too fragmented ...
            if ((iterations > max_iter) && (P->free_vars < iter_free_limit))
                return count;
            p = (VARPool *)p->NEXT;
        }
        if (start == head)
            break;
        p    = head;
        stop = start;
    }
    return count;
}

// Creates the very first pool block.
static POOL_NOINLINE VARPool *varpool_first(PIFAlizator *P) {
    void    *PIF  = P;
    VARPool *POOL = (VARPool *)FAST_MALLOC(PIF, sizeof(VARPool));
    POOL->POOL_VARS = POOL_BLOCK_SIZE;
    POOL->FIRST_VAR = 0;
    POOL->NEXT      = NULL;
    POOL->PREV      = NULL;
    POOL->PIF       = PIF;
    for (int i = 0; i < POOL_BLOCK_SIZE; i++)
        POOL->POOL[i].flags = -1;
    P->POOL       = POOL;
    P->free_vars += POOL_BLOCK_SIZE;
    return POOL;
}

// Slow path of AllocMultipleVars: first block, walk of the existing pools, brand new blocks.
static POOL_NOINLINE void varpool_alloc_slow(PIFAlizator *P, void **context, int count, int offset) {
    void    *PIF  = P;
    VARPool *POOL = (VARPool *)P->POOL;
    if (!POOL)
        POOL = varpool_first(P);

    // existing pools first (cached pool if it has room, else the head of the list)
    VARPool *CACHED = (VARPool *)P->CACHEDPOOL;
    VARPool *start  = (CACHED && CACHED->POOL_VARS) ? CACHED : POOL;
    count = varpool_fill(P, POOL, start, context, offset, count, 1000, 10000);
    if (!count)
        return;

    // whatever is left goes into brand new blocks
    while (count) {
        VARPool *NEXT_POOL = (VARPool *)FAST_MALLOC(PIF, sizeof(VARPool));
        if (!NEXT_POOL) {
            P->out->ClientError(ERR1400 "\n");
            exit(-100);
        }
        int take = count < POOL_BLOCK_SIZE ? count : POOL_BLOCK_SIZE;
        NEXT_POOL->FIRST_VAR = take;
        NEXT_POOL->POOL_VARS = POOL_BLOCK_SIZE - take;
        P->free_vars        += NEXT_POOL->POOL_VARS;
        NEXT_POOL->PIF       = PIF;
        VariableDATA *v = NEXT_POOL->POOL;
        int i;
        for (i = 0; i < take; i++) {
            v[i].flags        = i;
            context[offset++] = &v[i];
        }
        for (; i < POOL_BLOCK_SIZE; i++)
            v[i].flags = -1;
        count -= take;

        NEXT_POOL->PREV = POOL->PREV;
        NEXT_POOL->NEXT = POOL;
        POOL->PREV      = NEXT_POOL;
        P->POOL         = NEXT_POOL;
        POOL            = NEXT_POOL;
        if (NEXT_POOL->POOL_VARS)
            P->CACHEDPOOL = NEXT_POOL;
    }
}

void AllocMultipleVars(void **context, void *PIF, int count, int offset) {
    // at least one variable (this_ref)
    if (!count)
        count = 1;

    PIFAlizator *P = (PIFAlizator *)PIF;

    // fast path: the cached pool can take the whole request
    VARPool *C = (VARPool *)P->CACHEDPOOL;
    if (POOL_LIKELY(C != NULL) && POOL_LIKELY(C->POOL_VARS >= count)) {
        int got = varpool_grab(C, context, offset, count);
        P->free_vars -= got;
        if (POOL_UNLIKELY(!C->POOL_VARS))
            P->CACHEDPOOL = (VARPool *)C->NEXT; // keep the cache on a pool with room
        if (POOL_LIKELY(got == count))
            return;
        count -= got;
    }
    varpool_alloc_slow(P, context, count, offset);
}

// Slow path of AllocVAR: first block, walk of the existing pools, or a brand new block.
static POOL_NOINLINE void *varpool_alloc1_slow(PIFAlizator *P) {
    void    *PIF  = P;
    VARPool *POOL = (VARPool *)P->POOL;
    if (!POOL)
        POOL = varpool_first(P);

    VARPool *CACHED = (VARPool *)P->CACHEDPOOL;
    VARPool *start  = (CACHED && CACHED->POOL_VARS) ? CACHED : POOL;
    void    *got[1];
    int     off = 0;
    if (!varpool_fill(P, POOL, start, got, off, 1, 200, 1000))
        return got[0];

    VARPool *NEXT_POOL = (VARPool *)FAST_MALLOC(PIF, sizeof(VARPool));
    if (!NEXT_POOL) {
        P->out->ClientError(ERR1400 "\n");
        exit(-100);
    }
    NEXT_POOL->FIRST_VAR = 1;
    NEXT_POOL->PIF       = PIF;
    NEXT_POOL->POOL_VARS = POOL_BLOCK_SIZE - 1;
    P->free_vars        += NEXT_POOL->POOL_VARS;
    for (int i = 1; i < POOL_BLOCK_SIZE; i++)
        NEXT_POOL->POOL[i].flags = -1;
    NEXT_POOL->PREV = POOL->PREV;
    NEXT_POOL->NEXT = POOL;
    POOL->PREV      = NEXT_POOL;
    P->CACHEDPOOL   = NEXT_POOL;
    P->POOL         = NEXT_POOL;
    NEXT_POOL->POOL[0].flags = 0;
    return &NEXT_POOL->POOL[0];
}

void *AllocVAR(void *PIF) {
    if (POOL_UNLIKELY(!PIF)) {
        // pool variable
        VariableDATA *notPOOLED = (VariableDATA *)FAST_MALLOC(NULL, sizeof(VariableDATA));
        if (notPOOLED)
            notPOOLED->flags = -2;
        return notPOOLED;
    }
    PIFAlizator *P = (PIFAlizator *)PIF;

    // fast path: the cached pool still has a free slot
    VARPool *C = (VARPool *)P->CACHEDPOOL;
    if (POOL_LIKELY(C != NULL) && POOL_LIKELY(C->POOL_VARS)) {
        VariableDATA *v = varpool_take1(C);
        if (POOL_LIKELY(v != NULL)) {
            P->free_vars--;
            if (POOL_UNLIKELY(!C->POOL_VARS))
                P->CACHEDPOOL = (VARPool *)C->NEXT;
            POOL_PREFETCH_W(v + 1);
            return v;
        }
    }
    return varpool_alloc1_slow(P);
}

int ModuleCheckReachability(void *PIF) {
#ifndef SIMPLE_MULTI_THREADING
    char skip_reachability = ((PIFAlizator *)PIF)->skip_reachability;
    ((PIFAlizator *)PIF)->skip_reachability = 0;
    if (CheckReachability(PIF) > 0) {
        VarClean((PIFAlizator *)PIF, 0);
        ((PIFAlizator *)PIF)->skip_reachability = skip_reachability;
        return 1;
    }
    ((PIFAlizator *)PIF)->skip_reachability = skip_reachability;
    return 0;
#else
    return -1;
#endif
}


// Takes the first free slot of 'pool' at or after FIRST_VAR (everything below FIRST_VAR is allocated).
// Keeps the cached pool pointing at a pool that still has room: when this one fills up,
// the cache moves on to the next pool in the list instead of staying on a full pool.
template <class POOLT, class OBJT, class CNT, class CACHEDT>
static inline OBJT *pool_take(POOLT *pool, CNT &free_count, CACHEDT &cached, int block) {
    OBJT *o = pool->POOL + pool->FIRST_VAR;
    for (int i = pool->FIRST_VAR; i < block; i++, o++) {
        if (o->flags == -1) {
            o->flags     = i;
            o->reachable = 0;
            int left        = --pool->POOL_VARS;
            pool->FIRST_VAR = left ? i + 1 : block;
            if (--free_count)
                cached = left ? pool : (POOLT *)pool->NEXT;
            return o;
        }
    }
    return NULL;
}

// Looks for a free slot starting at the cached pool. If the walk falls off the end of the list,
// it retries once from the head up to the pool it started at, so free slots in front of the
// cache are reused instead of allocating a new block. Same "less than one block free" cut-off as before.
template <class POOLT, class OBJT, class CNT, class CACHEDT>
static OBJT *pool_find(POOLT *head, CNT &free_count, CACHEDT &cached, int block) {
    if (!free_count)
        return NULL;
    POOLT *start = cached ? (POOLT *)cached : head;
    POOLT *stop  = NULL;
    POOLT *p     = start;
    for (int pass = 0; pass < 2; pass++) {
        while (p != stop) {
            if (p->POOL_VARS) {
                OBJT *o = pool_take<POOLT, OBJT>(p, free_count, cached, block);
                if (o)
                    return o;
            }
            if (free_count < block)
                return NULL;
            p = (POOLT *)p->NEXT;
        }
        if (start == head)
            break;
        p    = head;
        stop = start;
    }
    return NULL;
}

void *AllocClassObject(void *PIF) {
    PIFAlizator *P = (PIFAlizator *)PIF;
    ALLOC_LOCK
#ifndef SIMPLE_MULTI_THREADING
    if (PIF) {
        int delta = P->object_count - P->last_gc_run;
        if (POOL_UNLIKELY(delta >= P->dirty_limit)) {
            if (!CheckReachability(PIF)) {
                // good boy, good programmer
                if (P->dirty_limit < DIRTY_LIMIT) {
                    P->dirty_limit *= 3;
                    if (P->dirty_limit > DIRTY_LIMIT)
                        P->dirty_limit = DIRTY_LIMIT;
                } else
                    P->dirty_limit = P->object_count * 2;
            }
        }
    }
#endif
    P->object_count++;

    // fast path: the cached pool still has a free slot
    ClassPool *CACHED = (ClassPool *)P->CACHEDCLASSPOOL;
    if (POOL_LIKELY(CACHED != NULL) && POOL_LIKELY(CACHED->POOL_VARS)) {
        CompiledClass *o = pool_take<ClassPool, CompiledClass>(CACHED, P->free_class_objects, P->CACHEDCLASSPOOL, OBJECT_POOL_BLOCK_SIZE);
        if (POOL_LIKELY(o != NULL)) {
            ALLOC_UNLOCK
            return o;
        }
    }

    ClassPool *POOL = (ClassPool *)P->CLASSPOOL;
    int       i;
    if (!POOL) {
        POOL            = (ClassPool *)OBJECT_MALLOC(PIF, sizeof(ClassPool));
        POOL->FIRST_VAR = 0;
        POOL->POOL_VARS = OBJECT_POOL_BLOCK_SIZE;
        POOL->NEXT      = NULL;
        POOL->PREV      = NULL;
        POOL->PIF       = PIF;
        for (i = 0; i < OBJECT_POOL_BLOCK_SIZE; i++)
            POOL->POOL[i].flags = -1;
        P->CLASSPOOL           = POOL;
        P->free_class_objects += OBJECT_POOL_BLOCK_SIZE;
    }

    CompiledClass *found = pool_find<ClassPool, CompiledClass>(POOL, P->free_class_objects, P->CACHEDCLASSPOOL, OBJECT_POOL_BLOCK_SIZE);
    if (found) {
        ALLOC_UNLOCK
        return found;
    }

    ClassPool *NEXT_POOL = (ClassPool *)OBJECT_MALLOC(PIF, sizeof(ClassPool));
    if (!NEXT_POOL) {
        P->out->ClientError(ERR1400 "\n");
        exit(-100);
    }
    NEXT_POOL->FIRST_VAR = 1;
    NEXT_POOL->PIF       = PIF;
    NEXT_POOL->POOL_VARS = OBJECT_POOL_BLOCK_SIZE - 1;
    P->free_class_objects += NEXT_POOL->POOL_VARS;
    for (i = 1; i < OBJECT_POOL_BLOCK_SIZE; i++)
        NEXT_POOL->POOL[i].flags = -1;
    NEXT_POOL->PREV = POOL->PREV;
    NEXT_POOL->NEXT = POOL;
    POOL->PREV      = NEXT_POOL;
    P->CACHEDCLASSPOOL = NEXT_POOL;
    P->CLASSPOOL       = NEXT_POOL;
    NEXT_POOL->POOL[0].flags     = 0;
    NEXT_POOL->POOL[0].reachable = 0;
    ALLOC_UNLOCK
    return &NEXT_POOL->POOL[0];
}

void FreeClassObject(void *refObject) {
    if (!refObject)
        return;

    if (((struct CompiledClass *)refObject)->flags == -1)
        return;

    ClassPool   *CURRENT = (ClassPool *)(((uintptr_t)refObject) - sizeof(CompiledClass) * (((struct CompiledClass *)refObject)->flags) - POOL_OFFSET(ClassPool, POOL));
    PIFAlizator *PIF     = (PIFAlizator *)CURRENT->PIF;
    ALLOC_LOCK
    // memset(refObject, 0, sizeof(CompiledClass));
    ((PIFAlizator *)PIF)->object_count--;
    PIF->free_class_objects++;
    if (((struct CompiledClass *)refObject)->flags < CURRENT->FIRST_VAR)
        CURRENT->FIRST_VAR = ((struct CompiledClass *)refObject)->flags;
    ((struct CompiledClass *)refObject)->flags = -1;
    CURRENT->POOL_VARS++;
    ClassPool *PREV = (ClassPool *)CURRENT->PREV;
    ClassPool *NEXT = (ClassPool *)CURRENT->NEXT;
    if ((CURRENT->POOL_VARS == OBJECT_POOL_BLOCK_SIZE) && (PREV)) {
        PREV->NEXT = NEXT;
        if (NEXT)
            NEXT->PREV = CURRENT->PREV;
        PIF->free_class_objects -= OBJECT_POOL_BLOCK_SIZE;
        if (PIF->CACHEDCLASSPOOL == CURRENT)
            PIF->CACHEDCLASSPOOL = NULL;
        OBJECT_FREE(PIF, CURRENT);
    } else
    if ((CURRENT != PIF->CLASSPOOL) && (CURRENT->POOL_VARS > ((ClassPool *)PIF->CLASSPOOL)->POOL_VARS)) {
        PIF->CACHEDCLASSPOOL = CURRENT;
        if (NEXT)
            NEXT->PREV = CURRENT->PREV;
        if (PREV)
            PREV->NEXT = NEXT;

        CURRENT->NEXT = PIF->CLASSPOOL;
        CURRENT->PREV = NULL;
        ((ClassPool *)PIF->CLASSPOOL)->PREV = CURRENT;
        PIF->CLASSPOOL = CURRENT;
    }
    //}
    ALLOC_UNLOCK
}

/*void FreeMultipleObjects(void **refObjects, int count) {
    CompiledClass **CONTEXT = (CompiledClass **)refObjects;
    for (int i = 0; i < count; i++) {
        CompiledClass *refObject = CONTEXT[i];
        if ((refObject) && (refObject->flags >= 0)) {
            ClassPool *CURRENT = (ClassPool *)(((uintptr_t)refObject) - sizeof(CompiledClass) * (((struct CompiledClass *)refObject)->flags) - POOL_OFFSET(ClassPool, POOL));
            if (refObject->flags < CURRENT->FIRST_VAR)
                CURRENT->FIRST_VAR = refObject->flags;
            PIFAlizator *PIF = (PIFAlizator *)CURRENT->PIF;
            PIF->free_class_objects++;
            refObject->flags = -1;
            CURRENT->POOL_VARS++;
            ((PIFAlizator *)PIF)->object_count--;
            if (CURRENT->POOL_VARS == OBJECT_POOL_BLOCK_SIZE) {
                ClassPool *PREV = (ClassPool *)CURRENT->PREV;
                ClassPool *NEXT = (ClassPool *)CURRENT->NEXT;
                if (PREV) {
                    PREV->NEXT = NEXT;
                    if (NEXT)
                        NEXT->PREV = CURRENT->PREV;
                    PIF->free_class_objects -= OBJECT_POOL_BLOCK_SIZE;
                    if (PIF->CACHEDCLASSPOOL == CURRENT)
                        PIF->CACHEDCLASSPOOL = NULL;
                    OBJECT_FREE(CURRENT);
                }
            }
        }
    }
}*/


void *AllocArray(void *PIF, bool skip_top) {
    if (!PIF) {
        Array *notPOOLED = (struct Array *)OBJECT_MALLOC(NULL, sizeof(Array));
        if (notPOOLED)
            notPOOLED->flags = -2;
        return notPOOLED;
    }

    PIFAlizator *P = (PIFAlizator *)PIF;
    ALLOC_LOCK
#ifndef SIMPLE_MULTI_THREADING
    int delta = P->object_count - P->last_gc_run;
    if (POOL_UNLIKELY(delta >= P->dirty_limit) && (!skip_top)) {
        if (!CheckReachability(PIF, skip_top)) {
            // good boy, good programmer
            if (P->dirty_limit < DIRTY_LIMIT) {
                P->dirty_limit *= 2;
                if (P->dirty_limit > DIRTY_LIMIT)
                    P->dirty_limit = DIRTY_LIMIT;
            }
        }
    }
#endif
    P->object_count++;

    // fast path: the cached pool still has a free slot
    ArrayPool *CACHED = (ArrayPool *)P->CACHEDARRAYPOOL;
    if (POOL_LIKELY(CACHED != NULL) && POOL_LIKELY(CACHED->POOL_VARS)) {
        Array *o = pool_take<ArrayPool, Array>(CACHED, P->free_arrays, P->CACHEDARRAYPOOL, ARRAY_POOL_BLOCK_SIZE);
        if (POOL_LIKELY(o != NULL)) {
            ALLOC_UNLOCK
            return o;
        }
    }

    ArrayPool *POOL = (ArrayPool *)P->ARRAYPOOL;
    int       i;
    if (!POOL) {
        POOL            = (ArrayPool *)OBJECT_MALLOC(PIF, sizeof(ArrayPool));
        POOL->FIRST_VAR = 0;
        POOL->POOL_VARS = ARRAY_POOL_BLOCK_SIZE;
        POOL->NEXT      = NULL;
        POOL->PREV      = NULL;
        POOL->PIF       = PIF;
        for (i = 0; i < ARRAY_POOL_BLOCK_SIZE; i++)
            POOL->POOL[i].flags = -1;
        P->ARRAYPOOL    = POOL;
        P->free_arrays += ARRAY_POOL_BLOCK_SIZE;
    }

    Array *found = pool_find<ArrayPool, Array>(POOL, P->free_arrays, P->CACHEDARRAYPOOL, ARRAY_POOL_BLOCK_SIZE);
    if (found) {
        ALLOC_UNLOCK
        return found;
    }

    ArrayPool *NEXT_POOL = (ArrayPool *)OBJECT_MALLOC(PIF, sizeof(ArrayPool));
    if (!NEXT_POOL) {
        P->out->ClientError(ERR1400 "\n");
        exit(-100);
    }
    NEXT_POOL->FIRST_VAR = 1;
    NEXT_POOL->PIF       = PIF;
    NEXT_POOL->POOL_VARS = ARRAY_POOL_BLOCK_SIZE - 1;
    P->free_arrays += NEXT_POOL->POOL_VARS;
    for (i = 1; i < ARRAY_POOL_BLOCK_SIZE; i++)
        NEXT_POOL->POOL[i].flags = -1;
    NEXT_POOL->PREV = POOL->PREV;
    NEXT_POOL->NEXT = POOL;
    POOL->PREV      = NEXT_POOL;
    P->CACHEDARRAYPOOL = NEXT_POOL;
    P->ARRAYPOOL       = NEXT_POOL;
    NEXT_POOL->POOL[0].flags     = 0;
    NEXT_POOL->POOL[0].reachable = 0;
    ALLOC_UNLOCK
    return &NEXT_POOL->POOL[0];
}

void FreeArray(void *refObject) {
    if (!refObject)
        return;

    if (((struct Array *)refObject)->flags == -1)
        return;

    if (((struct Array *)refObject)->flags == -2) {
        // not a pooled array (module-created array) for backwards compatibility
        OBJECT_FREE(NULL, refObject);
        return;
    }

    ArrayPool   *CURRENT = (ArrayPool *)(((uintptr_t)refObject) - sizeof(Array) * (((struct Array *)refObject)->flags) - POOL_OFFSET(ArrayPool, POOL));
    PIFAlizator *PIF     = (PIFAlizator *)CURRENT->PIF;
    ALLOC_LOCK
        ((PIFAlizator *)PIF)->object_count--;
    PIF->free_arrays++;
    if (((struct Array *)refObject)->flags < CURRENT->FIRST_VAR)
        CURRENT->FIRST_VAR = ((struct Array *)refObject)->flags;
    ((struct Array *)refObject)->flags = -1;
    CURRENT->POOL_VARS++;
    ArrayPool *PREV = (ArrayPool *)CURRENT->PREV;
    ArrayPool *NEXT = (ArrayPool *)CURRENT->NEXT;
    if ((CURRENT->POOL_VARS == ARRAY_POOL_BLOCK_SIZE) && (PREV)) {
        PREV->NEXT = NEXT;
        if (NEXT)
            NEXT->PREV = CURRENT->PREV;
        PIF->free_arrays -= ARRAY_POOL_BLOCK_SIZE;
        if (PIF->CACHEDARRAYPOOL == CURRENT)
            PIF->CACHEDARRAYPOOL = NULL;
        OBJECT_FREE(PIF, CURRENT);
    } else
    if ((CURRENT != PIF->ARRAYPOOL) && (CURRENT->POOL_VARS > ((ArrayPool *)PIF->ARRAYPOOL)->POOL_VARS)) {
        PIF->CACHEDARRAYPOOL = CURRENT;
        if (NEXT)
            NEXT->PREV = CURRENT->PREV;
        PREV->NEXT = NEXT;

        CURRENT->NEXT = PIF->ARRAYPOOL;
        CURRENT->PREV = NULL;
        ((ArrayPool *)PIF->ARRAYPOOL)->PREV = CURRENT;
        PIF->ARRAYPOOL = CURRENT;
    }
    //}
    ALLOC_UNLOCK
}

int MarkRecursiveClass(void *PIF, struct CompiledClass *CC, signed char reach_id_flag, signed char forced_flag) {
    CC->reachable = (CC->reachable & 0x1C) | reach_id_flag;
    const ClassCode *base = CC->_Class;
    int       res   = 1;
    if (!CC->_CONTEXT)
        return res;

#ifdef USE_RECURSIVE_MARKINGS
    for (int i = 0; i < base->DataMembersCount; i++) {
        VariableDATA *Var = CC->_CONTEXT[i];
        if ((Var) && (Var->CLASS_DATA)) {
            if ((Var->TYPE == VARIABLE_CLASS) || (Var->TYPE == VARIABLE_DELEGATE)) {
                CompiledClass *CC2 = (struct CompiledClass *)DYNAMIC_DATA(Var);
                if ((CC2->reachable & 0x03) != reach_id_flag)
                    res += MarkRecursiveClass(PIF, CC2, reach_id_flag, forced_flag ? forced_flag : CC2->reachable & 0x1C);
                CC2->reachable |= forced_flag;
            } else
            if (Var->TYPE == VARIABLE_ARRAY) {
                Array *ARR2 = (struct Array *)Var->CLASS_DATA;
                if ((ARR2->reachable & 0x03) != reach_id_flag)
                    res += MarkRecursive(PIF, ARR2, reach_id_flag, forced_flag ? forced_flag : ARR2->reachable & 0x1C);
                ARR2->reachable |= forced_flag;
            }
        }
    }
#else
    int           inspectSize = INITIAL_INSPECT_SIZE;
    CompiledClass **toInspect = (CompiledClass **)realloc(NULL, sizeof(struct CompiledClass *) * inspectSize);
    toInspect[0] = CC;
    int inspectPos = 1;
    for (int j = 0; j < inspectPos; j++) {
        CC   = toInspect[j];
        base = CC->_Class;
        for (int i = 0; i < base->DataMembersCount; i++) {
            VariableDATA *Var = CC->_CONTEXT[i];
            if ((Var) && (Var->CLASS_DATA)) {
                if ((Var->TYPE == VARIABLE_CLASS) || (Var->TYPE == VARIABLE_DELEGATE)) {
                    CompiledClass *CC2 = (struct CompiledClass *)DYNAMIC_DATA(Var);
                    if ((CC2->reachable & 0x03) != reach_id_flag) {
                        if (CC2->_CONTEXT) {
                            if (inspectPos < inspectSize)
                                toInspect[inspectPos++] = CC2;
                            else {
                                inspectSize            += INSPECT_INCREMENT;
                                toInspect               = (CompiledClass **)realloc(toInspect, sizeof(struct CompiledClass *) * inspectSize);
                                toInspect[inspectPos++] = CC2;
                            }
                        }
                        CC2->reachable = (CC2->reachable & 0x1C) | reach_id_flag;
                        if ((!forced_flag) && (CC2->reachable & 0x1C))
                            res += MarkRecursiveClass(PIF, CC2, reach_id_flag, 0x1C);
                    }
                    CC2->reachable |= forced_flag;
                } else
                if (Var->TYPE == VARIABLE_ARRAY) {
                    Array *ARR2 = (struct Array *)Var->CLASS_DATA;
                    if ((ARR2->reachable & 0x03) != reach_id_flag)
                        res += MarkRecursive(PIF, ARR2, reach_id_flag, forced_flag ? forced_flag : ARR2->reachable & 0x1C);
                    ARR2->reachable |= forced_flag;
                }
            }
        }
    }
    free(toInspect);
#endif
    return res;
}

int MarkRecursive(void *PIF, struct Array *arr, signed char reach_id_flag, signed char forced_flag) {
    arr->reachable = (arr->reachable & 0x1C) | reach_id_flag;
    int      res      = 1;
    NODE     *CURRENT = arr->FIRST;
    for (intptr_t i = 0; i < arr->NODE_COUNT; i++) {
        for (intptr_t j = 0; j < CURRENT->COUNT; j++) {
            VariableDATA *Var = CURRENT->ELEMENTS [j];
            if ((Var) && (Var->CLASS_DATA)) {
                if ((Var->TYPE == VARIABLE_CLASS) || (Var->TYPE == VARIABLE_DELEGATE)) {
                    CompiledClass *CC2 = (struct CompiledClass *)DYNAMIC_DATA(Var);
                    if ((CC2->reachable & 0x03) != reach_id_flag)
                        res += MarkRecursiveClass(PIF, CC2, reach_id_flag, forced_flag ? forced_flag : CC2->reachable & 0x1C);
                    CC2->reachable |= forced_flag;
                } else
                if (Var->TYPE == VARIABLE_ARRAY) {
                    Array *ARR2 = (struct Array *)Var->CLASS_DATA;
                    if ((ARR2->reachable & 0x03) != reach_id_flag)
                        res += MarkRecursive(PIF, ARR2, reach_id_flag, forced_flag ? forced_flag : ARR2->reachable & 0x1C);
                    ARR2->reachable |= forced_flag;
                }
            }
        }
        NODE *NEXT = CURRENT->NEXT;
        CURRENT = NEXT;
    }
    return res;
}

int ClearRecursive(void *PIF, struct CompiledClass *CC, int CLSID, signed char reach_id_flag, signed char forced_flag) {
    const ClassCode *base = CC->_Class;
    CC->reachable = (CC->reachable & 0x1C) | reach_id_flag;
    int       res   = 1;
    if (!CC->_CONTEXT)
        return res;

    for (int i = 0; i < base->DataMembersCount; i++) {
        VariableDATA *Var = CC->_CONTEXT[i];
        if ((Var) && (Var->CLASS_DATA)) {
            if ((Var->TYPE == VARIABLE_CLASS) || (Var->TYPE == VARIABLE_DELEGATE)) {
                CompiledClass *CC2 = (struct CompiledClass *)DYNAMIC_DATA(Var);
                if ((CC2->reachable & 0x03) != reach_id_flag) {
                    if (CC2->_Class->GetCLSID() == CLSID) {
                        CLASS_CHECK(Var, NULL);
                        Var->TYPE = VARIABLE_NUMBER;
                        Var->NUMBER_DATA = 0;
                    } else {
                        ClearRecursive(PIF, CC2, CLSID, reach_id_flag, forced_flag);
                        CC2->reachable |= forced_flag;
                    }
                }
            } else
            if (Var->TYPE == VARIABLE_ARRAY) {
                Array *ARR2 = (struct Array *)Var->CLASS_DATA;
                if ((ARR2->reachable & 0x03) != reach_id_flag) {
                    // ClearRecursive(PIF, ARR2, CLSID, reach_id_flag, forced_flag);
                    ARR2->reachable |= forced_flag;
                }
            }
        }
    }
    return res;
}

int ClearRecursive(void *PIF, Array *arr, int CLSID, signed char reach_id_flag, signed char forced_flag) {
    arr->reachable = (arr->reachable & 0x1C) | reach_id_flag;
    int      res      = 1;
    NODE     *CURRENT = arr->FIRST;
    for (intptr_t i = 0; i < arr->NODE_COUNT; i++) {
        for (intptr_t j = 0; j < CURRENT->COUNT; j++) {
            VariableDATA *Var = CURRENT->ELEMENTS [j];
            if ((Var) && (Var->CLASS_DATA)) {
                if ((Var->TYPE == VARIABLE_CLASS) || (Var->TYPE == VARIABLE_DELEGATE)) {
                    CompiledClass *CC2 = (struct CompiledClass *)DYNAMIC_DATA(Var);
                    if ((CC2->reachable & 0x03) != reach_id_flag)
                        res += ClearRecursive(PIF, CC2, CLSID, reach_id_flag, forced_flag ? forced_flag : CC2->reachable & 0x1C);
                    CC2->reachable |= forced_flag;
                    if (CompiledClass_GetClass(CC2)->GetCLSID() == CLSID) {
                        CLASS_CHECK(Var, NULL);
                        Var->TYPE = VARIABLE_NUMBER;
                        Var->NUMBER_DATA = 0;
                    }
                } else
                if (Var->TYPE == VARIABLE_ARRAY) {
                    Array *ARR2 = (struct Array *)Var->CLASS_DATA;
                    if ((ARR2->reachable & 0x03) != reach_id_flag)
                        res += ClearRecursive(PIF, ARR2, CLSID, reach_id_flag, forced_flag ? forced_flag : ARR2->reachable & 0x1C);
                    ARR2->reachable |= forced_flag;
                }
            }
        }
        NODE *NEXT = CURRENT->NEXT;
        CURRENT = NEXT;
    }
    return res;
}

int ClearVariablesByCLSID(void *PIF, int CLSID) {
    if ((!PIF) || (!((PIFAlizator *)PIF)->RootInstance) || (((PIFAlizator *)PIF)->in_gc))
        return 0;
    int cleared = 1;
    ((PIFAlizator *)PIF)->in_gc = 1;
    GCRoot *root = ((PIFAlizator *)PIF)->GCROOT;
    while (root) {
        SCStack *STACK_TRACE = (SCStack *)((SCStack *)root->STACK_TRACE)->ROOT;
        if (STACK_TRACE)
            STACK_TRACE = (SCStack *)STACK_TRACE->TOP;

        while (STACK_TRACE) {
            if (STACK_TRACE->len == -1) {
                // concurrent write, abort
                //ALLOC_UNLOCK
                ((PIFAlizator *)PIF)->in_gc = 0;
                return 0;
            }
            STACK_TRACE = (SCStack *)STACK_TRACE->PREV;
        }
        root = (GCRoot *)root->NEXT;
    }

    CompiledClass *CC_ROOT = (struct CompiledClass *)((PIFAlizator *)PIF)->RootInstance;
    if ((!CC_ROOT) || (CompiledClass_GetClass(CC_ROOT)->GetCLSID() == CLSID)) {
        ((PIFAlizator *)PIF)->in_gc = 0;
        return 0;
    }
    signed char  reach_id_flag = CC_ROOT->reachable & 0x03;

    if (reach_id_flag == 1)
        reach_id_flag = 2;
    else
        reach_id_flag = 1;

    ClearRecursive(PIF, CC_ROOT, CLSID, reach_id_flag, 0);

    if (((PIFAlizator *)PIF)->var_globals)
        ClearRecursive(PIF, (struct Array *)((PIFAlizator *)PIF)->var_globals, CLSID, reach_id_flag, 0);

    root = ((PIFAlizator *)PIF)->GCROOT;
    while (root) {
        SCStack *STACK_TRACE = (SCStack *)((SCStack *)root->STACK_TRACE)->ROOT;
        if (STACK_TRACE)
            STACK_TRACE = (SCStack *)STACK_TRACE->TOP;

        while (STACK_TRACE) {
            VariableDATA **context = (VariableDATA **)STACK_TRACE->LOCAL_CONTEXT;
            if (context) {
                for (int i = 0; i < STACK_TRACE->len; i++) {
                    VariableDATA *Var = context[i];
                    if ((Var) && (Var->CLASS_DATA)) {
                        if ((Var->TYPE == VARIABLE_CLASS) || (Var->TYPE == VARIABLE_DELEGATE)) {
                            CompiledClass *CC2 = (struct CompiledClass *)DYNAMIC_DATA(Var);
                            if ((CC2->reachable & 0x03) != reach_id_flag)
                                ClearRecursive(PIF, CC2, CLSID, reach_id_flag, CC2->reachable & 0x1C);
                            if (CompiledClass_GetClass(CC2)->GetCLSID() == CLSID) {
                                CLASS_CHECK(Var, NULL);
                                Var->TYPE = VARIABLE_NUMBER;
                                Var->NUMBER_DATA = 0;
                            }
                        } else
                        if (Var->TYPE == VARIABLE_ARRAY) {
                            Array *ARR2 = (struct Array *)Var->CLASS_DATA;
                            if ((ARR2->reachable & 0x03) != reach_id_flag)
                                ClearRecursive(PIF, ARR2, CLSID, reach_id_flag, ARR2->reachable & 0x1C);
                        }
                    }
                }
            }
            STACK_TRACE = (SCStack *)STACK_TRACE->PREV;
        }
        root = (GCRoot *)root->NEXT;
    }
    // =================================== //
    ArrayPool *ARRAYPOOL = (ArrayPool *)((PIFAlizator *)PIF)->ARRAYPOOL;
    while (ARRAYPOOL) {
        if (ARRAYPOOL->POOL_VARS < ARRAY_POOL_BLOCK_SIZE) {
            for (int i = 0; i < ARRAY_POOL_BLOCK_SIZE; i++) {
                Array *ARR = &ARRAYPOOL->POOL[i];
                if ((ARR->flags >= 0) && (ARR->reachable >= 0x1C)) {
                    if ((ARR->reachable & 0x03) != reach_id_flag)
                        ClearRecursive(PIF, ARR, CLSID, reach_id_flag, ARR->reachable & 0x1C);
                }
            }
        }
        ARRAYPOOL = (ArrayPool *)ARRAYPOOL->NEXT;
    }
    ClassPool *POOL = (ClassPool *)((PIFAlizator *)PIF)->CLASSPOOL;
    while (POOL) {
        if (POOL->POOL_VARS < OBJECT_POOL_BLOCK_SIZE) {
            for (int i = 0; i < OBJECT_POOL_BLOCK_SIZE; i++) {
                CompiledClass *CC = &POOL->POOL[i];
                if ((CC->flags >= 0) && (CC->reachable >= 0x1C)) {
                    if (CompiledClass_GetClass(CC)->GetCLSID() == CLSID)
                        cleared = 0;
                    if ((CC->reachable & 0x03) != reach_id_flag)
                        ClearRecursive(PIF, CC, CLSID, reach_id_flag, CC->reachable & 0x1C);
                }
            }
        }
        POOL = (ClassPool *)POOL->NEXT;
    }
    // =================================== //
    ((PIFAlizator *)PIF)->in_gc = 0;
    return cleared;
}

int CheckReachability(void *PIF, bool skip_top) {
    if ((!PIF) || (!((PIFAlizator *)PIF)->RootInstance) || (((PIFAlizator *)PIF)->in_gc))
        return -1;

    if (((PIFAlizator *)PIF)->skip_reachability) {
        ((PIFAlizator *)PIF)->skip_reachability = 2;
        return -2;
    }

    ((PIFAlizator *)PIF)->in_gc = 1;
    int res = 0;
    //ALLOC_LOCK
    // ============================================================================== //
    // check if garbage collector may run
    // do this before entering the loop (and modifying states)
    GCRoot *root = ((PIFAlizator *)PIF)->GCROOT;
    while (root) {
        SCStack *STACK_TRACE = (SCStack *)((SCStack *)root->STACK_TRACE)->ROOT;
        if (STACK_TRACE)
            STACK_TRACE = (SCStack *)STACK_TRACE->TOP;

        while (STACK_TRACE) {
            if (STACK_TRACE->len == -1) {
                // concurrent write, abort
                //ALLOC_UNLOCK
                ((PIFAlizator *)PIF)->in_gc = 0;
                return 0;
            }
            STACK_TRACE = (SCStack *)STACK_TRACE->PREV;
        }
        root = (GCRoot *)root->NEXT;
    }
    // ============================================================================== //

    CompiledClass *CC_ROOT      = (struct CompiledClass *)((PIFAlizator *)PIF)->RootInstance;
    signed char   reach_id_flag = CC_ROOT->reachable & 0x03;

    if (reach_id_flag == 1)
        reach_id_flag = 2;
    else
        reach_id_flag = 1;

    if (CC_ROOT)
        MarkRecursiveClass(PIF, CC_ROOT, reach_id_flag, 0);
    if (((PIFAlizator *)PIF)->var_globals)
        MarkRecursive(PIF, (struct Array *)((PIFAlizator *)PIF)->var_globals, reach_id_flag, 0);

    root = ((PIFAlizator *)PIF)->GCROOT;
    while (root) {
        SCStack *STACK_TRACE = (SCStack *)((SCStack *)root->STACK_TRACE)->ROOT;
        if (STACK_TRACE) {
            STACK_TRACE = (SCStack *)STACK_TRACE->TOP;
            if ((STACK_TRACE) && (skip_top))
                STACK_TRACE = (SCStack *)STACK_TRACE->PREV;
        }

        while (STACK_TRACE) {
            VariableDATA **context = (VariableDATA **)STACK_TRACE->LOCAL_CONTEXT;
            if (context) {
                for (int i = 0; i < STACK_TRACE->len; i++) {
                    VariableDATA *Var = context[i];
                    if ((Var) && (Var->CLASS_DATA)) {
                        if ((Var->TYPE == VARIABLE_CLASS) || (Var->TYPE == VARIABLE_DELEGATE)) {
                            CompiledClass *CC2 = (struct CompiledClass *)DYNAMIC_DATA(Var);
                            if ((CC2->reachable & 0x03) != reach_id_flag)
                                MarkRecursiveClass(PIF, CC2, reach_id_flag, CC2->reachable & 0x1C);
                        } else
                        if (Var->TYPE == VARIABLE_ARRAY) {
                            Array *ARR2 = (struct Array *)Var->CLASS_DATA;
                            if ((ARR2->reachable & 0x03) != reach_id_flag)
                                MarkRecursive(PIF, ARR2, reach_id_flag, ARR2->reachable & 0x1C);
                        }
                    }
                }
            }
            STACK_TRACE = (SCStack *)STACK_TRACE->PREV;
        }
        root = (GCRoot *)root->NEXT;
    }

    if (((PIFAlizator *)PIF)->Promises) {
        for (INTEGER i = 0; i < ((PIFAlizator *)PIF)->PromisesAllocated; i ++) {
            struct PromiseData *pdata = &((PIFAlizator *)PIF)->Promises[i];
            if (pdata->ID) {
                for (INTEGER j = 0; j < ((Optimizer *)((ClassMember *)pdata->CM)->OPTIMIZER)->dataCount; j ++) {
                    VariableDATA *Var = pdata->LOCAL_CONTEXT[j];
                    if ((Var) && (Var->CLASS_DATA)) {
                        if ((Var->TYPE == VARIABLE_CLASS) || (Var->TYPE == VARIABLE_DELEGATE)) {
                            CompiledClass *CC2 = (struct CompiledClass *)DYNAMIC_DATA(Var);
                            if ((CC2->reachable & 0x03) != reach_id_flag)
                                MarkRecursiveClass(PIF, CC2, reach_id_flag, CC2->reachable & 0x1C);
                        } else
                        if (Var->TYPE == VARIABLE_ARRAY) {
                            Array *ARR2 = (struct Array *)Var->CLASS_DATA;
                            if ((ARR2->reachable & 0x03) != reach_id_flag)
                                MarkRecursive(PIF, ARR2, reach_id_flag, ARR2->reachable & 0x1C);
                        }
                    }
                }
            }
        }
    }
    // Mark locked objects.
    // A C library may hold a lock on an object or array.
    // In this case, all child object must be locked to avoid 
    // garbage collected.
    // =================================== //
    ClassPool *POOL = (ClassPool *)((PIFAlizator *)PIF)->CLASSPOOL;
    while (POOL) {
        if (POOL->POOL_VARS < OBJECT_POOL_BLOCK_SIZE) {
            for (int i = 0; i < OBJECT_POOL_BLOCK_SIZE; i++) {
                CompiledClass *CC = &POOL->POOL[i];
                if ((CC->flags >= 0) && (CC->reachable >= 0x1C)) {
                    if ((CC->reachable & 0x03) != reach_id_flag)
                        MarkRecursiveClass(PIF, CC, reach_id_flag, CC->reachable & 0x1C);
                }
            }
        }
        POOL = (ClassPool *)POOL->NEXT;
    }
    ArrayPool *ARRAYPOOL = (ArrayPool *)((PIFAlizator *)PIF)->ARRAYPOOL;
    while (ARRAYPOOL) {
        if (ARRAYPOOL->POOL_VARS < ARRAY_POOL_BLOCK_SIZE) {
            for (int i = 0; i < ARRAY_POOL_BLOCK_SIZE; i++) {
                Array *ARR = &ARRAYPOOL->POOL[i];
                if ((ARR->flags >= 0) && (ARR->reachable >= 0x1C)) {
                    if ((ARR->reachable & 0x03) != reach_id_flag)
                        MarkRecursive(PIF, ARR, reach_id_flag, ARR->reachable & 0x1C);
                }
            }
        }
        ARRAYPOOL = (ArrayPool *)ARRAYPOOL->NEXT;
    }
    // =================================== //

    GarbageCollector __gc_obj;
    GarbageCollector __gc_array;
    GarbageCollector __gc_vars;

    POOL = (ClassPool *)((PIFAlizator *)PIF)->CLASSPOOL;
    while (POOL) {
        if (POOL->POOL_VARS < OBJECT_POOL_BLOCK_SIZE) {
            for (int i = 0; i < OBJECT_POOL_BLOCK_SIZE; i++) {
                CompiledClass *CC = &POOL->POOL[i];
                if ((CC->flags >= 0) && (CC->reachable < 0x1C)) {
                    if (CC->reachable != reach_id_flag) {
                        res++;
                        CC->reachable = reach_id_flag;
                        __gc_obj.Reference(CC);
                        CompiledClass__GO_GARBAGE(CC, PIF, &__gc_obj, &__gc_array, &__gc_vars, reach_id_flag);
                    }
                }
            }
        }
        POOL = (ClassPool *)POOL->NEXT;
    }

    int arr = 0;
    ARRAYPOOL = (ArrayPool *)((PIFAlizator *)PIF)->ARRAYPOOL;
    while (ARRAYPOOL) {
        if (ARRAYPOOL->POOL_VARS < ARRAY_POOL_BLOCK_SIZE) {
            for (int i = 0; i < ARRAY_POOL_BLOCK_SIZE; i++) {
                Array *ARR = &ARRAYPOOL->POOL[i];
                if ((ARR->flags >= 0) && (ARR->reachable < 0x1C)) {
                    if (ARR->reachable != reach_id_flag) {
                        res++;
                        __gc_array.Reference(ARR);
                        ARR->reachable = reach_id_flag;
                        Array_GO_GARBAGE(ARR, PIF, &__gc_obj, &__gc_array, &__gc_vars, reach_id_flag);
                    }
                }
            }
        }
        ARRAYPOOL = (ArrayPool *)ARRAYPOOL->NEXT;
    }
    //======================================================//
    // DO NOT CALL DESTRUCTORS
    // multiple issues with variable reference count being incremented while destructor is called
    __gc_obj.Call_All_Destructors(PIF);
    __gc_obj.EndOfExecution_SayBye_Objects();
    __gc_array.EndOfExecution_SayBye_Arrays();
    __gc_vars.EndOfExecution_SayBye_Variables();
    //ALLOC_UNLOCK
    ((PIFAlizator *)PIF)->in_gc = 0;
    ((PIFAlizator *)PIF)->last_gc_run = ((PIFAlizator *)PIF)->object_count;

    if (res > ((PIFAlizator *)PIF)->dirty_limit / 10)
        ((PIFAlizator *)PIF)->dirty_limit = 1000;
    return res;
}

void AddGCRoot(void *PIF, void *CONTEXT) {
    ALLOC_LOCK
    GCRoot *root = (GCRoot *)FAST_MALLOC(PIF, sizeof(GCRoot));

    root->STACK_TRACE            = CONTEXT;
    root->NEXT                   = ((PIFAlizator *)PIF)->GCROOT;
    ((PIFAlizator *)PIF)->GCROOT = root;
    ALLOC_UNLOCK
}

void RemoveGCRoot(void *PIF, void *CONTEXT) {
    ALLOC_LOCK
    GCRoot *root = ((PIFAlizator *)PIF)->GCROOT;
    GCRoot *prec = 0;

    while (root) {
        if (root->STACK_TRACE == CONTEXT) {
            if (prec)
                prec->NEXT = root->NEXT;
            else
                ((PIFAlizator *)PIF)->GCROOT = (GCRoot *)root->NEXT;
            FAST_FREE(PIF, root);
            break;
        }
        prec = root;
        root = (GCRoot *)root->NEXT;
    }
    ALLOC_UNLOCK
}

int GetMemoryStatistics(void *PIF, void *RESULT) {
    if (((PIFAlizator *)PIF)->in_gc)
        return 0;
    ((PIFAlizator *)PIF)->in_gc = 1;
    VariableDATA *objects_var = Array_ModuleGet((struct Array *)RESULT, "objects");
    VariableDATA *array_var   = Array_ModuleGet((struct Array *)RESULT, "arrays");
    VariableDATA *array_elements   = Array_ModuleGet((struct Array *)RESULT, "arrays_elements");

    CLASS_CHECK(objects_var, NULL);
    CLASS_CHECK(array_var, NULL);
    CLASS_CHECK(array_elements, NULL);

    objects_var->TYPE       = VARIABLE_NUMBER;
    array_var->TYPE         = VARIABLE_NUMBER;
    objects_var->CLASS_DATA = new_Array(PIF);
    // array_var->CLASS_DATA   = new(AllocArray((PIFAlizator *)PIF))Array(PIF);
    objects_var->TYPE       = VARIABLE_ARRAY;
    // array_var->TYPE         = VARIABLE_ARRAY;

    ((struct Array *)objects_var->CLASS_DATA)->reachable = 0x1C;
    // ((struct Array *)array_var->CLASS_DATA)->reachable = 0x1C;

#ifdef POOL_BLOCK_ALLOC
    VariableDATA *variable_var  = Array_ModuleGet((struct Array *)RESULT, "variables");
    VariableDATA *string_var    = Array_ModuleGet((struct Array *)RESULT, "strings");
    VariableDATA *number_var    = Array_ModuleGet((struct Array *)RESULT, "numbers");
    VariableDATA *delegate_var  = Array_ModuleGet((struct Array *)RESULT, "delegates");
    VariableDATA *lock_obj_var  = Array_ModuleGet((struct Array *)RESULT, "objects_locked");
    VariableDATA *lock_arr_var  = Array_ModuleGet((struct Array *)RESULT, "arrays_locked");
    VariableDATA *var_pools     = Array_ModuleGet((struct Array *)RESULT, "variables_pools");
    VariableDATA *var_pool_var  = Array_ModuleGet((struct Array *)RESULT, "variables_pool_memory");
    VariableDATA *var_pool_unallocated  = Array_ModuleGet((struct Array *)RESULT, "unallocated_variables");
    VariableDATA *obj_pool_var  = Array_ModuleGet((struct Array *)RESULT, "objects_pool_memory");
    VariableDATA *arr_pool_var  = Array_ModuleGet((struct Array *)RESULT, "arrays_pool_memory");
#endif
    VariableDATA *string_memory = Array_ModuleGet((struct Array *)RESULT, "strings_memory");
    VariableDATA *memory = Array_ModuleGet((struct Array *)RESULT, "memory");
    VariableDATA *unreachable_objects = Array_ModuleGet((struct Array *)RESULT, "unreachable_objects");
    VariableDATA *unreachable_arrays  = Array_ModuleGet((struct Array *)RESULT, "unreachable_arrays");

    VariableDATA *obj_pools     = Array_ModuleGet((struct Array *)RESULT, "objects_pools");
    VariableDATA *obj_unallocated = Array_ModuleGet((struct Array *)RESULT, "unallocated_objects");
    VariableDATA *arr_pools     = Array_ModuleGet((struct Array *)RESULT, "arrays_pools");
    VariableDATA *arr_unallocated = Array_ModuleGet((struct Array *)RESULT, "unallocated_arrays");
#ifdef POOL_BLOCK_ALLOC
    VARPool *NEXT_POOL = ((PIFAlizator *)PIF)->POOL;
    while (NEXT_POOL) {
        var_pool_var->NUMBER_DATA += sizeof(VARPool);
        var_pools->NUMBER_DATA++;
        if (NEXT_POOL->POOL_VARS) {
            for (int i = 0; i < POOL_BLOCK_SIZE; i++) {
                // exclude stack-allocated variables
                if ((NEXT_POOL->POOL[i].flags != -1) && (NEXT_POOL->POOL[i].LINKS > 0)) {
                    variable_var->NUMBER_DATA += 1;
                    memory->NUMBER_DATA       += sizeof(VariableDATA);
                    switch (NEXT_POOL->POOL[i].TYPE) {
                        case VARIABLE_NUMBER:
                            number_var->NUMBER_DATA += 1;
                            break;

                        case VARIABLE_STRING:
                            string_var->NUMBER_DATA += 1;
                            if (NEXT_POOL->POOL[i].CLASS_DATA) {
                                intptr_t len = plainstring_memory_length((struct plainstring *)NEXT_POOL->POOL[i].CLASS_DATA);
                                memory->NUMBER_DATA        += sizeof(struct plainstring);
                                string_memory->NUMBER_DATA += len;
                            }
                            break;

                        case VARIABLE_DELEGATE:
                            delegate_var->NUMBER_DATA += 1;
                            break;
                    }
                } else
                    var_pool_unallocated->NUMBER_DATA ++;
            }
        }
        NEXT_POOL = (VARPool *)NEXT_POOL->NEXT;
    }
#endif
    ALLOC_LOCK
    CompiledClass *CC_ROOT      = (struct CompiledClass *)((PIFAlizator *)PIF)->RootInstance;
    signed char   reach_id_flag = CC_ROOT->reachable & 0x03;
    signed char   root_flag_before = CC_ROOT ? (CC_ROOT->reachable & 0x03) : 0;

    if (reach_id_flag == 1)
        reach_id_flag = 2;
    else
        reach_id_flag = 1;
    if (CC_ROOT)
        MarkRecursiveClass(PIF, CC_ROOT, reach_id_flag, 0);
    if (((PIFAlizator *)PIF)->var_globals)
        MarkRecursive(PIF, (struct Array *)((PIFAlizator *)PIF)->var_globals, reach_id_flag, 0);

    GCRoot *root = ((PIFAlizator *)PIF)->GCROOT;
    while (root) {
        SCStack *STACK_TRACE = (SCStack *)((SCStack *)root->STACK_TRACE)->ROOT;
        if (STACK_TRACE)
            STACK_TRACE = (SCStack *)STACK_TRACE->TOP;

        while (STACK_TRACE) {
            if (STACK_TRACE->len == -1) {
                // concurrent write, abort
                ALLOC_UNLOCK
                ((PIFAlizator *)PIF)->in_gc = 0;
                return 0;
            }
            VariableDATA **context = (VariableDATA **)STACK_TRACE->LOCAL_CONTEXT;
            if (context) {
                for (int i = 0; i < STACK_TRACE->len; i++) {
                    VariableDATA *Var = context[i];
                    if ((Var) && (Var->CLASS_DATA)) {
                        if ((Var->TYPE == VARIABLE_CLASS) || (Var->TYPE == VARIABLE_DELEGATE)) {
                            CompiledClass *CC2 = (struct CompiledClass *)DYNAMIC_DATA(Var);
                            if ((CC2->reachable & 0x03) != reach_id_flag)
                                MarkRecursiveClass(PIF, CC2, reach_id_flag, CC2->reachable & 0x1C);
                        } else
                        if (Var->TYPE == VARIABLE_ARRAY) {
                            Array *ARR2 = (struct Array *)Var->CLASS_DATA;
                            if ((ARR2->reachable & 0x03) != reach_id_flag)
                                MarkRecursive(PIF, ARR2, reach_id_flag, ARR2->reachable & 0x1C);
                        }
                    }
                }
            }
            STACK_TRACE = (SCStack *)STACK_TRACE->PREV;
        }
        root = (GCRoot *)root->NEXT;
    }

    // Mark locked objects.
    // A C library may hold a lock on an object or array.
    // In this case, all child object must be locked to avoid 
    // garbage collected.
    // =================================== //
    ClassPool *POOL = (ClassPool *)((PIFAlizator *)PIF)->CLASSPOOL;
    while (POOL) {
        obj_pools->NUMBER_DATA ++;
        if (POOL->POOL_VARS < OBJECT_POOL_BLOCK_SIZE) {
            for (int i = 0; i < OBJECT_POOL_BLOCK_SIZE; i++) {
                CompiledClass *CC = &POOL->POOL[i];
                if ((CC->flags >= 0) && (CC->reachable >= 0x1C)) {
                    if ((CC->reachable & 0x03) != reach_id_flag) {
#ifdef POOL_BLOCK_ALLOC
                        lock_obj_var->NUMBER_DATA++;
#endif
                        MarkRecursiveClass(PIF, CC, reach_id_flag, CC->reachable & 0x1C);
                    }
                }
            }
        }
        POOL = (ClassPool *)POOL->NEXT;
    }
    ArrayPool *ARRAYPOOL = (ArrayPool *)((PIFAlizator *)PIF)->ARRAYPOOL;
    while (ARRAYPOOL) {
        arr_pools->NUMBER_DATA ++;
        if (ARRAYPOOL->POOL_VARS < ARRAY_POOL_BLOCK_SIZE) {
            for (int i = 0; i < ARRAY_POOL_BLOCK_SIZE; i++) {
                Array *ARR = &ARRAYPOOL->POOL[i];
                if ((ARR->flags >= 0) && (ARR->reachable >= 0x1C)) {
                    if ((ARR->reachable & 0x03) != reach_id_flag) {
#ifdef POOL_BLOCK_ALLOC
                        lock_arr_var->NUMBER_DATA++;
#endif
                        MarkRecursive(PIF, ARR, reach_id_flag, ARR->reachable & 0x1C);
                    }
                }
            }
        }
        ARRAYPOOL = (ArrayPool *)ARRAYPOOL->NEXT;
    }
    // =================================== //
    POOL = (ClassPool *)((PIFAlizator *)PIF)->CLASSPOOL;
    while (POOL) {
#ifdef POOL_BLOCK_ALLOC
        obj_pool_var->NUMBER_DATA += sizeof(ClassPool);
#endif
        if (POOL->POOL_VARS < OBJECT_POOL_BLOCK_SIZE) {
            for (int i = 0; i < OBJECT_POOL_BLOCK_SIZE; i++) {
                CompiledClass *CC = &POOL->POOL[i];
                if (CC->flags >= 0) {
                    VariableDATA *ref = Array_ModuleGet((struct Array *)objects_var->CLASS_DATA, CompiledClass_GetClass(CC)->NAME.c_str());
                    ref->NUMBER_DATA    += 1;
                    memory->NUMBER_DATA += sizeof(CompiledClass);
                    memory->NUMBER_DATA += CompiledClass_GetClass(CC)->DataMembersCount * sizeof(VariableDATA *);
                    if ((CC->flags >= 0) && (CC->reachable < 0x1C) && (CC->reachable != reach_id_flag))
                        unreachable_objects->NUMBER_DATA += 1;
                } else
                    obj_unallocated->NUMBER_DATA++;
            }
        }
        POOL = (ClassPool *)POOL->NEXT;
    }
    ARRAYPOOL = (ArrayPool *)((PIFAlizator *)PIF)->ARRAYPOOL;
    intptr_t  index      = 0;
    intptr_t  all_arrays = 0;
    while (ARRAYPOOL) {
#ifdef POOL_BLOCK_ALLOC
        arr_pool_var->NUMBER_DATA += sizeof(ArrayPool);
#endif
        if (ARRAYPOOL->POOL_VARS < ARRAY_POOL_BLOCK_SIZE) {
            for (int i = 0; i < ARRAY_POOL_BLOCK_SIZE; i++) {
                Array *ARR = &ARRAYPOOL->POOL[i];
                if (ARR->flags >= 0) {
                    // VariableDATA *ref = ((struct Array *)array_var->CLASS_DATA)->ModuleGet(index++);
                    // ref->NUMBER_DATA = ARR->Count();
                    array_var->NUMBER_DATA ++;
                    all_arrays += Array_Count(ARR);
                    memory->NUMBER_DATA += sizeof(Array) + Array_Count(ARR) * sizeof(VariableDATA *) + ARR->NODE_COUNT * sizeof(NODE) + ARR->KeysCount/KEY_INCREMENT * KEY_INCREMENT * sizeof(ArrayKey);
                    if (ARR->KeysCount % KEY_INCREMENT)
                        memory->NUMBER_DATA += KEY_INCREMENT * sizeof(ArrayKey);
                    ArrayKey *KEYS = ARR->Keys;
                    if (KEYS) {
                        for (int j = 0; j < ARR->KeysCount; j++) {
                            if (KEYS[j].KEY)
                                string_memory->NUMBER_DATA += strlen(KEYS[j].KEY) + 1;
                        }
                    }
                    if ((ARR->flags >= 0) && (ARR->reachable < 0x1C) && (ARR->reachable != reach_id_flag))
                        unreachable_arrays->NUMBER_DATA += 1;
                } else
                    arr_unallocated->NUMBER_DATA++;
            }
        }
        ARRAYPOOL = (ArrayPool *)ARRAYPOOL->NEXT;
    }
    array_elements->NUMBER_DATA = all_arrays;
    // the marking above is only for statistics: put the root flag back, otherwise the next
    // garbage collection picks the flag of the unmarked (garbage) objects and frees them inconsistently
    if (CC_ROOT)
        CC_ROOT->reachable = (CC_ROOT->reachable & ~0x03) | root_flag_before;
    ((PIFAlizator *)PIF)->in_gc = 0;
    ALLOC_UNLOCK
    return 0;
}

CachedFILE *cached_fopen(const char *filename, const char *mode) {
    CachedFILE *fin = 0;
    FILE       *in  = fopen(filename, mode);

    if (in) {
        fin = (CachedFILE *)malloc(sizeof(CachedFILE));
        if (fin) {
            fin->buf_fill = 0;
            fin->buf_pos  = 0;
            fin->in       = in;
            return fin;
        } else {
            fclose(in);
        }
    }
    return 0;
}

int cached_fclose(CachedFILE *in) {
    int res = 0;

    if (in) {
        res = fclose(in->in);
        free(in);
    }
    return res;
}

int cached_fseek(CachedFILE *in, intptr_t offset, int origin) {
    switch (origin) {
        case SEEK_CUR:
            {
                int delta = in->buf_fill - in->buf_pos;
                if ((offset >= 0) && (offset < delta)) {
                    in->buf_pos += offset;
                } else {
                    offset -= delta;
                    if (offset) {
                        fseek(in->in, offset, SEEK_CUR);
                    }
                    in->buf_fill = 0;
                    in->buf_pos  = 0;
                }
            }
            return 0;
            break;

        case SEEK_SET:
        case SEEK_END:
        default:
            in->buf_fill = 0;
            in->buf_pos  = 0;
            return fseek(in->in, offset, origin);
            break;
    }
    return -1;
}

int cached_fread(void *buf, size_t size, size_t len, CachedFILE *in) {
    int total_size = size * len;
    int total      = 0;

    if ((!size) || (!len))
        return 0;

    if ((!in->buf_fill) || (in->buf_pos >= in->buf_fill)) {
        in->buf_fill = fread(in->sbuf, 1, sizeof(in->sbuf), in->in);
        in->buf_pos  = 0;
    }
    if (in->buf_fill > 0) {
        int remaining = in->buf_fill - in->buf_pos;
        if (total_size <= remaining) {
            memcpy(buf, in->sbuf + in->buf_pos, total_size);
            in->buf_pos += total_size;
            total        = total_size;
        } else {
            if (remaining > 0) {
                memcpy(buf, in->sbuf + in->buf_pos, remaining);
                total      += remaining;
                total_size -= remaining;
            }
            do {
                in->buf_fill = fread(in->sbuf, 1, sizeof(in->sbuf), in->in);
                in->buf_pos  = 0;
                if (in->buf_fill > 0) {
                    if (total_size <= in->buf_fill) {
                        memcpy(((char *)buf) + total, in->sbuf, total_size);
                        in->buf_pos = total_size;
                        total      += total_size;
                        break;
                    } else {
                        memcpy(((char *)buf) + total, in->sbuf, in->buf_fill);
                        total      += in->buf_fill;
                        total_size -= in->buf_fill;
                        in->buf_pos = in->buf_fill;
                    }
                }
            } while (in->buf_fill > 0);
        }
    }
    return total / size;
}

#ifdef __BIG_ENDIAN__
#ifndef swap16
#define swap16(x) (((x & 0x00ff) << 8) | ((x & 0xff00) >> 8))
#endif
#ifndef swap32
#define swap32(x) (((x & 0x000000ff) << 24) | ((x & 0xff000000) >> 24) | ((x & 0x00ff0000) >> 8) | ((x & 0x0000ff00) << 8))
#endif

#error "Not tested on big endian. Please remove this error from main.cpp"
int concept_fwrite_int(const void *ptr, int size, int count, FILE * stream) {
    if (count == 1) {
        if (size == 2) {
            unsigned short n = *(unsigned short *)ptr;
            n = swap16(n);
            return concept_fwrite(&n, 2, 1, stream);
        } else
        if (size == 4) {
            unsigned int n = *(unsigned int *)ptr;
            n = swap32(n);
            return concept_fwrite(&n, 4, 1, stream);
        }
    } else
    if (count > 1) {
        int res = 0;
        if (size == 2) {
            unsigned short *ref = (unsigned short *)ptr;
            unsigned short *n = (unsigned short *)malloc(sizeof(unsigned short) * count);
            if (n) {
                for (int i = 0; i < count; i++)
                    n[i] = swap16(ref[i]);
                res = concept_fwrite(n, size, count, stream);
                free(n);
                return res;
            }
        } else
        if (size == 4) {
            unsigned int *ref = (unsigned int *)ptr;
            unsigned int *n = (unsigned int *)malloc(sizeof(unsigned int) * count);
            if (n) {
                for (int i = 0; i < count; i++)
                    n[i] = swap32(ref[i]);
                res = concept_fwrite(n, size, count, stream);
                free(n);
                return res;
            }
        }
    }
    return concept_fwrite(ptr, size, count, stream);
}

int concept_fread_int(void *buf, size_t size, size_t len, CachedFILE *in) {
    int res = concept_fread(buf, size, len, in);
    if (res > 0) {
        if (size == 2) {
            unsigned short *elements = (unsigned short *)buf;
            for (int i = 0; i < len; i++)
                elements[i] = swap16(elements[i]);
        } else
        if (size == 4) {
            unsigned int *elements = (unsigned int *)buf;
            for (int i = 0; i < len; i++)
                elements[i] = swap32(elements[i]);
        }
    }
    return res;
}
#endif

static int write_all(int fd, const void *data, int len) {
    const char *p = (const char *)data;
    while (len > 0) {
        int w = (int)write(fd, p, len);
        if (w > 0) {
            p   += w;
            len -= w;
        } else
        if ((w < 0) && (errno == EINTR))
            continue;
        else
            return 0;
    }
    return 1;
}

int NotifyParent(int pipe_out, int apid, int msg_id, const char *ptr, int len = -1) {
    if (!ptr)
        len = 0;
    else
    if (len < 0)
        len = strlen(ptr);
    if (RemoteNotifyParent) {
        return RemoteNotifyParent(pipe_out, apid, msg_id, len, ptr);
    }

    if ((apid <= 0) || (pipe_out <= 0)) {
        return 0;
    }

    int params[3];
    params[0] = apid;
    params[1] = msg_id;
    params[2] = len;

    if (!write_all(pipe_out, params, sizeof(int) * 3))
        return 0;
    if ((len > 0) && (!write_all(pipe_out, ptr, len)))
        return 0;
    return 1;
}

void DeturnatedPrint(void *PIF, const char *text, int len, void *userdata) {
    if (len < 0) {
        if (!text)
            return;
        len = strlen(text);
    }
    if (PIF)
        NotifyParent(((PIFAlizator *)PIF)->pipe_write, ((PIFAlizator *)PIF)->parent_apid, -10, text, len);
}

CONCEPT_DLL_API SetNotifyParent(NOTIFY_PARENT np) {
    RemoteNotifyParent = np;
    return 0;
}

CONCEPT_DLL_API SetDirectPipe(int direct_pipe) {
    cached_direct_pipe = direct_pipe;
    return 0;
}

CONCEPT_DLL_API SetArguments(int argc, char **argv) {
    PIFAlizator::argc = argc;
    PIFAlizator::argv = argv;

    return 0;
}

struct ThreadData {
    NOTIFY_PARENT RemoteNotifyParent;
    int           argc;
    char          **argv;
};

void *GetStaticData() {
#ifndef SINGLE_PROCESS_DLL
    ThreadData *td = new ThreadData();
    td->RemoteNotifyParent = RemoteNotifyParent;
    td->argc = PIFAlizator::argc;
    td->argv = PIFAlizator::argv;

    return td;
#else
    return 0;
#endif
}

void SetStaticData(void *data) {
#ifndef SINGLE_PROCESS_DLL
    ThreadData *td = (ThreadData *)data;
    RemoteNotifyParent = td->RemoteNotifyParent;
    PIFAlizator::argc  = td->argc;
    PIFAlizator::argv  = td->argv;

    delete td;
#endif
}

CONCEPT_DLL_API Concept_CachedInit(char *filename) {
    struct stat buf;
    char        lpBuffer[8192];
    AnsiString  accel_filename(filename);

    accel_filename += (char *)DEFAULT_BIN_EXTENSION;

#ifdef _WIN32
    AnsiString key;
    lpBuffer[8191] = 0;
    GetCurrentDirectory(8191, lpBuffer);
    int i = 0;
    while (lpBuffer[i]) {
        if (lpBuffer[i] == '\\')
            lpBuffer[i] = '/';
        i++;
    }
    key += lpBuffer;
    key += "/";
    key += filename;
#else
    AnsiString key;
    lpBuffer[8191] = 0;
    getcwd(lpBuffer, 8191);
    key += lpBuffer;
    key += "/";
    key += filename;
#endif
    FILE *in = fopen(accel_filename.c_str(), "rb");
    if (!in)
        return -2;
    fclose(in);

    if (!stat(accel_filename.c_str(), &buf)) {
        key += ":";
        key += AnsiString((intptr_t)buf.st_size);
        key += ":";
        key += AnsiString((intptr_t)buf.st_mtime);
    }

    cache_buffer = SHPoolOpen(key.c_str(), 0);
    SHLockWait(key.c_str());
    if (cache_buffer) {
        return 0xFFFF;
    }
    if (!cache_buffer) {
        if (!SHLock(key.c_str()))
            return -1;
        int size = PIFAlizator::ComputeSharedSize(accel_filename.c_str());
        if (size > 0) {
            // 255 bytes reserved ...
            size        += 0xFF;
            cache_buffer = SHPoolAlloc(key.c_str(), size, 0);
            // don't unlock the semaphore !!
            if (cache_buffer) {
                return size;
            }
        }
        SHUnLock();
    }
    return -1;
}

CONCEPT_DLL_API Concept_CachedDone(char *filename) {
    if (cache_buffer) {
        SHPoolFree(cache_buffer);
        cache_buffer = 0;
        SHUnLock();
    }
    return 0;
}

CONCEPT_DLL_API Concept_Compile(char *filename, char *inc_dir, char *lib_dir, ForeignPrint fp, SOCKET sock, int debug, DEBUGGER_CALLBACK DEBUGGER_TRAP, void *DEBUGGER_RESERVED, char *SERVER_PUBLIC_KEY, char *SERVER_PRIVATE_KEY, char *CLIENT_PUBLIC_KEY, int pipe_in, int pipe_out, int apid, int parent) {
    // programm internal form
    AnsiString S;

    if (S.LoadFile(filename)) {
        return -3;
    }

    SimpleStream SS(fp, sock);

    char is_cgi = 0;
    if (debug == -1) {
        is_cgi = 1;
        debug  = 0;
    }
#ifdef TIMMING
    intptr_t start = clock();
    SS.Print("PIF...");
#endif
    PIFAlizator PIF(inc_dir, lib_dir, &S, &SS, filename, debug, DEBUGGER_TRAP, DEBUGGER_RESERVED, SERVER_PUBLIC_KEY, SERVER_PRIVATE_KEY, CLIENT_PUBLIC_KEY);
    PIF.SetPipe(pipe_in, pipe_out, apid, parent, cached_direct_pipe);
    PIF.Execute();
#ifdef TIMMING
    intptr_t total = clock() - start;
    SS.Print("done\nIn: ");
    SS.Print((double)total);
    SS.Print("\n");
    SS.Print("OPTIMIZE...");
    start = clock();
#endif
    bool build_package = false;
    if (!PIF.ErrorCount()) {
        PIF.Optimize();
        build_package = !PIF.CheckRunable();

        if ((PIF.Errors.Count() == 1) && (build_package)) {
            PIF.Errors.Delete(PIF.Errors.Count() - 1);
        }

        if (build_package) {
            SS.Print("Building package ...\n");
        }
    }
#ifdef TIMMING
    total = clock() - start;
    SS.Print("done\nIn: ");
    SS.Print((double)total);
    SS.Print("\n");
#endif
    if (!PIF.ErrorCount()) {
        if ((PIF.WarningCount()) && (!is_cgi)) {
            SS.Print(PIF.PRINT_WARNINGS());
            SS.Print("\n\nThere are warnings.\n");
        }
        AnsiString accel_filename = AnsiString(filename);
        accel_filename += build_package ? (char *)DEFAULT_PACK_EXTENSION : (char *)DEFAULT_BIN_EXTENSION;
        PIF.Serialize(accel_filename, build_package);
        // set file times ...
        struct stat buf;
        if (!stat(filename, &buf)) {
            struct utimbuf timebuf;
            timebuf.actime  = buf.st_mtime;
            timebuf.modtime = buf.st_mtime;

            // set the time for the accel file
            utime(accel_filename.c_str(), &timebuf);
        }
    } else {
        SS.Print(PIF.PRINT_ERRORS(is_cgi));
        PIFAlizator::Shutdown();
        return -2;
    }
    PIFAlizator::Shutdown();
    return 0;
}

CONCEPT_DLL_API LastResult() {
    return last_result;
}

CONCEPT_DLL_API Concept_Execute(char *filename, char *inc_dir, char *lib_dir, ForeignPrint fp, SOCKET sock, int debug, DEBUGGER_CALLBACK DEBUGGER_TRAP, void *DEBUGGER_RESERVED, char *SERVER_PUBLIC_KEY, char *SERVER_PRIVATE_KEY, char *CLIENT_PUBLIC_KEY, int pipe_in, int pipe_out, int apid, int parent, void *userdata) {
    ForeignNotify fp_notify = 0;

    if ((parent > 0) && (pipe_out > 0))
        fp_notify = DeturnatedPrint;

    SimpleStream SS(fp, sock, fp_notify, userdata);
    AnsiString   S;
    if (S.LoadFile(filename)) {
        NotifyParent(pipe_out, parent, -6, "File not found");
        SS.Print(AnsiString("File '") + AnsiString(filename) + "' is not available\n", -1, -2);
        return -3;
    }

    char is_cgi = 0;

    if (debug == -2) {
        is_cgi = 1;
        debug  = 1;
    }

    if (debug == -1) {
        is_cgi = 1;
        debug  = 0;
    }
    PIFAlizator PIF(inc_dir, lib_dir, &S, &SS, filename, debug, DEBUGGER_TRAP, DEBUGGER_RESERVED, SERVER_PUBLIC_KEY, SERVER_PRIVATE_KEY, CLIENT_PUBLIC_KEY);
    PIF.SetPipe(pipe_in, pipe_out, apid, parent, cached_direct_pipe);
    if (atoi_null(getenv("SANDBOX")))
        PIF.sandbox = 1;
    NotifyParent(pipe_out, parent, -1, "Unserializing");
#ifdef TIMMING
    int start = clock();
#endif
    if ((!debug) && (!PIF.Unserialize(AnsiString(filename) + DEFAULT_BIN_EXTENSION))) {
        NotifyParent(pipe_out, parent, -1, "Optimizing");
        PIF.Optimize(0, true);
#ifdef TIMMING
        printf("Total time: %i\n", clock() - start);
#endif
        // in case we have some cache locking
        SHUnLock();
    } else {
        NotifyParent(pipe_out, parent, -1, "Compiling");
        PIF.Execute();
        if (!PIF.ErrorCount()) {
            NotifyParent(pipe_out, parent, -1, "Optimizing");
            PIF.Optimize();
        }
    }
    if (!PIF.ErrorCount()) {
        PIF.CheckRunable();
    }
    if (!PIF.ErrorCount()) {
        if ((PIF.WarningCount()) && (!is_cgi)) {
            SS.Print(PIF.PRINT_WARNINGS());
            SS.Print("\n\nThere are warnings.\n");
            NotifyParent(pipe_out, parent, -5, PIF.SerializeWarningsErrors(1));
        }
        NotifyParent(pipe_out, parent, -4, "Running");
        ClassCode *CC = (ClassCode *)PIF.GetStartingPoint();

        VariableDATA *STATIC_ENTRY = (VariableDATA *)VAR_ALLOC(&PIF);
        STATIC_ENTRY->CLASS_DATA  = 0;
        STATIC_ENTRY->LINKS       = 2;
        STATIC_ENTRY->NUMBER_DATA = 0;
        STATIC_ENTRY->TYPE        = VARIABLE_CLASS;
        STATIC_ENTRY->IS_PROPERTY_RESULT = 0;

        CC->CreateInstance(&PIF, STATIC_ENTRY, 0, 0, 0, NULL, 1);
        STATIC_ENTRY->CLASS_DATA = 0;

        VAR_FREE(STATIC_ENTRY);

        NotifyParent(pipe_out, parent, -6, "Done");
        last_result = PIF.last_result;
        if (PIF.ErrorCount()) {
            if (SS.AlreadyPrinted()) {
                SS.Print(PIF.PRINT_ERRORS(is_cgi ? 2 : 0));
            } else {
                SS.Print(PIF.PRINT_ERRORS(is_cgi));
            }
            if (!is_cgi) {
                SS.Print("There are RUN-TIME errors.", -1, -2);
            } else {
                SS.Print("\n\nThere are RUN-TIME errors.\n");
            }
            NotifyParent(pipe_out, parent, -2, PIF.SerializeWarningsErrors());
            PIFAlizator::Shutdown();
            return -1;
        }
    } else {
        if (SS.AlreadyPrinted()) {
            SS.Print(PIF.PRINT_ERRORS(is_cgi ? 2 : 0));
        } else {
            SS.Print(PIF.PRINT_ERRORS(is_cgi));
        }

        if (!is_cgi) {
            SS.Print("There are compile-time errors.", -1, -2);
        }

        NotifyParent(pipe_out, parent, -3, PIF.SerializeWarningsErrors());
        PIFAlizator::Shutdown();
        return -2;
    }
    PIFAlizator::Shutdown();
    return 0;
}

//-----------------------------------------------------------------------------------
CONCEPT_DLL_API SetCheckpointFunction(CHECK_POINT cp) {
    PIFAlizator::CheckPoint = cp;

    return 0;
}

//-----------------------------------------------------------------------------------
CONCEPT_DLL_API Concept_Execute2(char *filename, char *inc_dir, char *lib_dir, ForeignPrint fp, SOCKET sock, int debug, DEBUGGER_CALLBACK DEBUGGER_TRAP, void *DEBUGGER_RESERVED, char *SERVER_PUBLIC_KEY, char *SERVER_PRIVATE_KEY, char *CLIENT_PUBLIC_KEY, int pipe_in, int pipe_out, int apid, int parent, CHECK_POINT cp, void *userdata) {
    PIFAlizator::CheckPoint = cp;

    return Concept_Execute(filename, inc_dir, lib_dir, fp, sock, debug, DEBUGGER_TRAP, DEBUGGER_RESERVED, SERVER_PUBLIC_KEY, SERVER_PRIVATE_KEY, CLIENT_PUBLIC_KEY, pipe_in, pipe_out, apid, parent, userdata);
}

//-----------------------------------------------------------------------------------
CONCEPT_DLL_API Concept_GetSocket() {
    return PIFAlizator::refSOCKET;
}

//-----------------------------------------------------------------------------------
CONCEPT_DLL_API Concept_ExecuteBuffer(char *buffer, int len, char *inc_dir, char *lib_dir, ForeignPrint fp, SOCKET sock, int debug, DEBUGGER_CALLBACK DEBUGGER_TRAP, void *DEBUGGER_RESERVED, char *SERVER_PUBLIC_KEY, char *SERVER_PRIVATE_KEY, char *CLIENT_PUBLIC_KEY, int pipe_in, int pipe_out, int apid, int parent, CHECK_POINT cp, void *result, void *module_list, void *owner, void *userdata) {
    PIFAlizator::CheckPoint = cp;
    ForeignNotify fp_notify = 0;

    if ((parent > 0) && (pipe_out > 0))
        fp_notify = DeturnatedPrint;

    SimpleStream SS(fp, sock, fp_notify, userdata);
    AnsiString   S;
    S.LoadBuffer(buffer, len);

    char is_cgi = 0;

    if (debug == -2) {
        is_cgi = 1;
        debug  = 1;
    }

    if (debug == -1) {
        is_cgi = 1;
        debug  = 0;
    }
    PIFAlizator PIF(inc_dir, lib_dir, &S, &SS, "code", debug, DEBUGGER_TRAP, DEBUGGER_RESERVED, SERVER_PUBLIC_KEY, SERVER_PRIVATE_KEY, CLIENT_PUBLIC_KEY, NULL, result, module_list);
    PIF.is_buffer = 1;
    if (owner) {
        PIF.sandbox = ((PIFAlizator *)owner)->sandbox;
        PIF.FileName = ((PIFAlizator *)owner)->FileName;
    }

    PIF.SetPipe(pipe_in, pipe_out, apid, parent, cached_direct_pipe);
#ifdef TIMMING
    int start = clock();
#endif

    NotifyParent(pipe_out, parent, -1, "Compiling");
    PIF.Execute();
    if (!PIF.ErrorCount()) {
        NotifyParent(pipe_out, parent, -1, "Optimizing");
        PIF.Optimize();
    }
    if (!PIF.ErrorCount()) {
        PIF.CheckRunable();
    }
    if (!PIF.ErrorCount()) {
        if ((PIF.WarningCount()) && (!is_cgi)) {
            SS.Print(PIF.PRINT_WARNINGS());
            SS.Print("\n\nThere are warnings.\n");
            NotifyParent(pipe_out, parent, -5, PIF.SerializeWarningsErrors(1));
        }
        NotifyParent(pipe_out, parent, -4, "Running");
        ClassCode *CC = (ClassCode *)PIF.GetStartingPoint();

        VariableDATA *STATIC_ENTRY = (VariableDATA *)VAR_ALLOC(&PIF);
        STATIC_ENTRY->CLASS_DATA  = 0;
        STATIC_ENTRY->LINKS       = 2;
        STATIC_ENTRY->NUMBER_DATA = 0;
        STATIC_ENTRY->TYPE        = VARIABLE_CLASS;
        STATIC_ENTRY->IS_PROPERTY_RESULT = 0;

        CC->CreateInstance(&PIF, STATIC_ENTRY, 0, 0, 0, NULL, 1);
        STATIC_ENTRY->CLASS_DATA = 0;

        VAR_FREE(STATIC_ENTRY);

        NotifyParent(pipe_out, parent, -6, "Done");
        last_result = PIF.last_result;
        if (PIF.ErrorCount()) {
            if (SS.AlreadyPrinted()) {
                SS.Print(PIF.PRINT_ERRORS(is_cgi ? 2 : 0));
            } else {
                SS.Print(PIF.PRINT_ERRORS(is_cgi));
            }
            if (!is_cgi) {
                SS.Print("There are RUN-TIME errors.", -1, -2);
            } else {
                SS.Print("\n\nThere are RUN-TIME errors.\n");
            }
            NotifyParent(pipe_out, parent, -2, PIF.SerializeWarningsErrors());
            PIFAlizator::Shutdown();
            return -1;
        }
    } else {
        if (SS.AlreadyPrinted()) {
            SS.Print(PIF.PRINT_ERRORS(is_cgi ? 2 : 0));
        } else {
            SS.Print(PIF.PRINT_ERRORS(is_cgi));
        }

        if (!is_cgi) {
            SS.Print("There are compile-time errors.", -1, -2);
        }

        NotifyParent(pipe_out, parent, -3, PIF.SerializeWarningsErrors());
        PIFAlizator::Shutdown();
        return -2;
    }
    PIFAlizator::Shutdown();
    return 0;
}

//-----------------------------------------------------------------------------------
CONCEPT_DLL_API_HANDLER Concept_Execute3_Init(char *filename, char *inc_dir, char *lib_dir, ForeignPrint fp, SOCKET sock, int debug, DEBUGGER_CALLBACK DEBUGGER_TRAP, void *DEBUGGER_RESERVED, char *SERVER_PUBLIC_KEY, char *SERVER_PRIVATE_KEY, char *CLIENT_PUBLIC_KEY, int pipe_in, int pipe_out, int apid, int parent, void *userdata) {
    ForeignNotify fp_notify = 0;

    if ((parent > 0) && (pipe_out > 0))
        fp_notify = DeturnatedPrint;

    SimpleStream *SS = new SimpleStream(fp, sock, fp_notify, userdata);
    AnsiString   S;
    if (S.LoadFile(filename)) {
        NotifyParent(pipe_out, parent, -6, "File not found");
        SS->Print(AnsiString("File '") + AnsiString(filename) + "' is not available\n", -1, -2);
        delete SS;
        return 0;
    }

    char is_cgi = 0;

    if (debug == -2) {
        is_cgi = 1;
        debug  = 1;
    }

    if (debug == -1) {
        is_cgi = 1;
        debug  = 0;
    }
    PIFAlizator *PIF = new PIFAlizator(inc_dir, lib_dir, &S, SS, filename, debug, DEBUGGER_TRAP, DEBUGGER_RESERVED, SERVER_PUBLIC_KEY, SERVER_PRIVATE_KEY, CLIENT_PUBLIC_KEY);
    if (atoi_null(getenv("SANDBOX")))
        PIF->sandbox = 1;
    PIF->SetPipe(pipe_in, pipe_out, apid, parent, cached_direct_pipe);
    NotifyParent(pipe_out, parent, -1, "Unserializing");
    if ((!debug) && (!PIF->Unserialize(AnsiString(filename) + DEFAULT_BIN_EXTENSION))) {
        NotifyParent(pipe_out, parent, -1, "Optimizing");
        PIF->Optimize(0, true);
        // in case we have some cache locking
        SHUnLock();
    } else {
        NotifyParent(pipe_out, parent, -1, "Compiling");
        PIF->Execute();
        if (!PIF->ErrorCount()) {
            NotifyParent(pipe_out, parent, -1, "Optimizing");
            PIF->Optimize();
        }
    }
    if (!PIF->ErrorCount()) {
        PIF->CheckRunable();
    }
    if (!PIF->ErrorCount()) {
        if ((PIF->WarningCount()) && (!is_cgi)) {
            SS->Print(PIF->PRINT_WARNINGS());
            SS->Print("\n\nThere are warnings.\n");
            NotifyParent(pipe_out, parent, -5, PIF->SerializeWarningsErrors(1));
        }
        NotifyParent(pipe_out, parent, -4, "Running");

        ClassCode *CC = (ClassCode *)PIF->GetStartingPoint();

        Container *res = new Container;
        res->R1     = PIF;
        res->R2     = SS;
        res->R3     = CC;
        res->is_cgi = is_cgi;
        return res;
    } else {
        if (SS->AlreadyPrinted()) {
            SS->Print(PIF->PRINT_ERRORS(is_cgi ? 2 : 0));
        } else {
            SS->Print(PIF->PRINT_ERRORS(is_cgi));
        }

        if (!is_cgi) {
            SS->Print("There are compile-time errors.", -1, -2);
        }

        NotifyParent(pipe_out, parent, -3, PIF->SerializeWarningsErrors());
        delete PIF;
        delete SS;
        return 0;
    }
    return 0;
}

//-----------------------------------------------------------------------------------
CONCEPT_DLL_API Concept_Execute3_Run(void *PTR, SOCKET sock, int debug, DEBUGGER_CALLBACK DEBUGGER_TRAP, void *DEBUGGER_RESERVED, char *SERVER_PUBLIC_KEY, char *SERVER_PRIVATE_KEY, char *CLIENT_PUBLIC_KEY, int pipe_in, int pipe_out, int apid, int parent) {
    Container *Cptr = (Container *)PTR;

    char is_cgi = 0;

    if (debug == -2) {
        is_cgi = 1;
        debug  = 1;
    }

    if (debug == -1) {
        is_cgi = 1;
        debug  = 0;
    }

    if (!Cptr)
        return -1;
    SimpleStream *SS  = (SimpleStream *)Cptr->R2;
    PIFAlizator  *PIF = (PIFAlizator *)Cptr->R1;
    ClassCode    *CC  = (ClassCode *)Cptr->R3;
    SS->Reinit(sock);

    PIF->Adjust(debug, DEBUGGER_TRAP, DEBUGGER_RESERVED, SERVER_PUBLIC_KEY, SERVER_PRIVATE_KEY, CLIENT_PUBLIC_KEY);
    PIF->SetPipe(pipe_in, pipe_out, apid, parent, cached_direct_pipe);

    VariableDATA *STATIC_ENTRY = (VariableDATA *)VAR_ALLOC(PIF);
    STATIC_ENTRY->CLASS_DATA  = 0;
    STATIC_ENTRY->LINKS       = 2;
    STATIC_ENTRY->NUMBER_DATA = 0;
    STATIC_ENTRY->TYPE        = VARIABLE_CLASS;
    STATIC_ENTRY->IS_PROPERTY_RESULT = 0;

    CC->CreateInstance(PIF, STATIC_ENTRY, 0, 0, 0, 0, 0 );
    STATIC_ENTRY->CLASS_DATA = 0;

    VAR_FREE(STATIC_ENTRY);

    NotifyParent(pipe_out, parent, -6, "Done");
    last_result = PIF->last_result;
    if (PIF->ErrorCount()) {
        if (SS->AlreadyPrinted()) {
            SS->Print(PIF->PRINT_ERRORS(Cptr->is_cgi ? 2 : 0));
        } else {
            SS->Print(PIF->PRINT_ERRORS(Cptr->is_cgi));
        }
        if (!Cptr->is_cgi) {
            SS->Print("There are RUN-TIME errors.", -1, -2);
        } else {
            SS->Print("\n\nThere are RUN-TIME errors.\n");
        }

        NotifyParent(pipe_out, parent, -2, PIF->SerializeWarningsErrors());
        PIF->Clear();
        return 0;
    }
    PIF->Clear();
    return 0;
}

//-----------------------------------------------------------------------------------
CONCEPT_DLL_API Concept_Execute3_RunClone(void *PTR, SOCKET sock, int debug, DEBUGGER_CALLBACK DEBUGGER_TRAP, void *DEBUGGER_RESERVED, char *SERVER_PUBLIC_KEY, char *SERVER_PRIVATE_KEY, char *CLIENT_PUBLIC_KEY, int pipe_in, int pipe_out, int apid, int parent, int direct_pipe) {
    Container *Cptr = (Container *)PTR;

    char is_cgi = 0;

    if (debug == -2) {
        is_cgi = 1;
        debug  = 1;
    }

    if (debug == -1) {
        is_cgi = 1;
        debug  = 0;
    }

    if (!Cptr)
        return -1;

    ForeignNotify fp_notify = 0;

    if ((parent > 0) && (pipe_out > 0))
        fp_notify = DeturnatedPrint;

    SimpleStream *SSParent  = (SimpleStream *)Cptr->R2;
    PIFAlizator  *PIFParent = (PIFAlizator *)Cptr->R1;
    SimpleStream SS(SSParent->fprint, sock, fp_notify, SSParent->userdata);
    AnsiString   S;
    PIFAlizator  *PIF = new PIFAlizator("", "", &S, &SS, "", debug, DEBUGGER_TRAP, DEBUGGER_RESERVED, SERVER_PUBLIC_KEY, SERVER_PRIVATE_KEY, CLIENT_PUBLIC_KEY, PIFParent);
    if (PIFParent)
        PIF->sandbox = PIFParent->sandbox;
    PIF->SetPipe(pipe_in, pipe_out, apid, parent, direct_pipe);

    ClassCode *CC = (ClassCode *)Cptr->R3;

    VariableDATA *STATIC_ENTRY = (VariableDATA *)VAR_ALLOC(PIF);
    STATIC_ENTRY->CLASS_DATA  = 0;
    STATIC_ENTRY->LINKS       = 2;
    STATIC_ENTRY->NUMBER_DATA = 0;
    STATIC_ENTRY->TYPE        = VARIABLE_CLASS;
    STATIC_ENTRY->IS_PROPERTY_RESULT = 0;

    CC->CreateInstance(PIF, STATIC_ENTRY, 0, 0, 0, NULL, 1);
    STATIC_ENTRY->CLASS_DATA = 0;

    VAR_FREE(STATIC_ENTRY);

    NotifyParent(pipe_out, parent, -6, "Done");
    last_result = PIF->last_result;
    if (PIF->ErrorCount()) {
        if (SS.AlreadyPrinted()) {
            SS.Print(PIF->PRINT_ERRORS(Cptr->is_cgi ? 2 : 0));
        } else {
            SS.Print(PIF->PRINT_ERRORS(Cptr->is_cgi));
        }
        if (!Cptr->is_cgi) {
            SS.Print("There are RUN-TIME errors.", -1, -2);
        } else {
            SS.Print("\n\nThere are RUN-TIME errors.\n");
        }

        NotifyParent(pipe_out, parent, -2, PIF->SerializeWarningsErrors());
        delete PIF;
        return 0;
    }
    delete PIF;
    return 0;
}

//-----------------------------------------------------------------------------------
CONCEPT_DLL_API Concept_Execute3_Done(void *PTR) {
    Container *Cptr = (Container *)PTR;

    if (!Cptr)
        return -1;
    SimpleStream *SS  = (SimpleStream *)Cptr->R2;
    PIFAlizator  *PIF = (PIFAlizator *)Cptr->R1;

    delete Cptr;
    delete SS;
    delete PIF;
    PIFAlizator::Shutdown();
    return 0;
}

//-----------------------------------------------------------------------------------
#ifdef _WIN32
//-----------------------------------------------------------------------------------
// DLL Entry Point ... nothing ...
int WINAPI DllEntryPoint(HINSTANCE hinst, uintptr_t reason, void *lpReserved) {
    return 1;
}

//-----------------------------------------------------------------------------------
#endif

#ifdef STATIC_CLI

#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include <sys/stat.h> 
#include <stdio.h>
#include <time.h>
#ifdef _WIN32
    #include <direct.h>
    #define chdir _chdir
#else
#ifndef INI_PATH
    #define INI_PATH    "/usr/local/etc/concept.ini"
#endif
#ifndef LINUX_PATH
    #define LINUX_PATH  "/usr/local/bin/"
#endif
#endif

#define INI_FILE       "concept.ini" 

void Print(char *str, int length) {
    if (!str)
        return;

    if (length <= 0)
        length = strlen(str);

    do {
        size_t res = fwrite(str, 1, length, stdout);
        if (res == 0)
            break;
        str    += res;
        length -= (int)res;
    } while (length > 0);
} 

static int next_line = 0;
static int step_into = 0;

int DEBUGGER_TRAP(void **VDESC, void **CONTEXT, int Depth, int line, char *filename, GET_VARIABLE_PROC GVP, void *DEBUGGER_RESERVED, void *PIF, void *STACK_TRACE) {
    // to do !
    char varname[0xFF];
    char buffer[0xFFFF];
    char command[0xFF];
    size_t size;

    if ((!next_line) || (line == next_line) || (line < step_into)) {
        next_line = 0;
        step_into = 0;
        do {
            fprintf(stderr, "DEBUGGER TRAPPED ON LINE %i.\nOperation ('bt', 'stepover', 'stepinto', 'watch'/'p', 'break', 'goto', 'run') : ", line);
            command[0] = 0;
            fgets(command, sizeof(command), stdin);
            if (!strcmp(command, "stepover")) {
                next_line = line + 1;
                return 0;
            }
            if (!strcmp(command, "stepinto")) {
                step_into = line;
                return 0;
            }
            if (!strcmp(command, "break"))
                return 1;
            if (!strcmp(command, "run")) {
                next_line = -1;
                return 0;
            }
            if (!strcmp(command, "goto")) {
                fprintf(stderr, "Run to line : ");
                scanf("%d", &next_line);
                return 0;
            }
            if ((!strcmp(command, "watch")) || (!strcmp(command, "p"))) {
                fprintf(stderr, "Variable name : ");
                fgets(varname, sizeof(varname), stdin);
                if (GVP(0, VDESC, CONTEXT, Depth, varname, buffer, 0xFFFF, PIF, STACK_TRACE))
                    fprintf(stderr, "%s : %s\n", varname, buffer);
                else
                    fprintf(stderr, "%s : (variable not defined)\n", varname);
            }
            if ((!strcmp(command, "stack")) || (!strcmp(command, "bt"))) {
                if (GVP(-1, VDESC, CONTEXT, Depth, varname, buffer, 0xFFFF, PIF, STACK_TRACE))
                    fprintf(stderr, "%s\n", buffer);
                else
                    fprintf(stderr, "no stack info\n");
            }
        } while (1);
    }
    return 0;
}

#ifdef _WIN32
wchar_t *wstr(const char *utf8) {
    int     len    = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, NULL, 0);
    wchar_t *utf16 = (wchar_t *)malloc((len + 1) * sizeof(wchar_t));

    if (utf16) {
        int size = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, utf16, len);
        if (size == (size_t)(-1)) {
            free(utf16);
            utf16 = NULL;
        }
    }
    return utf16;
}
#endif

intptr_t ConceptGetPrivateProfileString(
    const char *lpAppName,
    const char *lpKeyName,
    const char *lpDefault,
    char *lpReturnedString,
    long nSize,
    const char *lpFileName, int *start_pos = 0, int *end_pos = 0, int *section_start = 0, int *f_size = 0) {
    FILE *in         = 0;
    long filesize    = 0;
    char *filebuffer = 0;
    char section_name[4096];
    char key_name[4096];
    int  error = 0;
    char found = 0;

#ifdef _WIN32
    wchar_t *fname = wstr(lpFileName);
    if (fname) {
        in = _wfopen(fname, L"rb");
        free(fname);
    } else
        in = fopen(lpFileName, "rb");
#else
    in = fopen(lpFileName, "rb");
#endif
    if (in) {
        fseek(in, 0L, SEEK_END);
        filesize = ftell(in);
        if (f_size)
            *f_size = filesize;
        fseek(in, 0L, SEEK_SET);
        if (filesize) {
            filebuffer = new char[filesize];
            if (filebuffer) {
                if (fread(filebuffer, 1, filesize, in) == filesize) {
                    char in_name           = 0;
                    char in_quote          = 0;
                    char in_looked_section = 0;
                    char in_looked_key     = 0;
                    char in_looked_value   = 0;
                    char in_comment        = 0;
                    char in_key            = 0;
                    char in_escape         = 0;
                    int  temp_pos          = 0;
                    int  key_pos           = 0;
                    int  value_pos         = 0;

                    section_name[0] = 0;
                    key_name[0]     = 0;

                    int i;
                    for (i = 0; i < filesize; i++) {
                        if (in_comment) {
                            if ((filebuffer[i] == '\n') || (filebuffer[i] == '\r'))
                                in_comment = 0;
                            continue;
                        }

                        if (((filebuffer[i] == '\n') || (filebuffer[i] == '\r')) && (in_looked_value)) {
                            lpReturnedString[value_pos++] = 0;
                            if (end_pos)
                                *end_pos = i;
                            break;
                        }

                        if (!in_quote) {
                            if (filebuffer[i] == ';') {
                                if (in_looked_value)
                                    break;
                                in_comment = 1;
                                continue;
                            }

                            if (filebuffer[i] == '[') {
                                // a inceput o sectziune noua, iar sectziunea precedenta este cea cautata ...
                                if (in_looked_section) {
                                    error = 1;
                                    break;
                                }
                                temp_pos = 0;
                                in_name  = 1;
                                continue;
                            }
                            if (in_name) {
                                if (filebuffer[i] == ']') {
                                    in_name = 0;
                                    section_name[temp_pos] = 0;
                                    if (!strcmp(section_name, lpAppName)) {
                                        in_looked_section = 1;
                                        if (section_start)
                                            *section_start = i + 1;
                                    }
                                    continue;
                                }
                                if ((filebuffer[i] == '\n') || (filebuffer[i] == '\r')) {
                                    in_name = 0;
                                    continue;
                                }
                                if (in_name)
                                    section_name[temp_pos++] = filebuffer[i];
                            }
                        }

                        // schimb flag-ul de ghilimele, daca le-am gasit ...
                        if (!in_name) {
                            if ((filebuffer[i] == '\\') && (!in_escape)) {
                                if ((i < filesize - 1) && (filebuffer[i + 1] == '"')) {
                                    in_escape = 1;
                                    continue;
                                }
                            }
                            if ((filebuffer[i] == '"') && (!in_escape)) {
                                in_quote = !in_quote;
                                continue;
                            }
                            if (((filebuffer[i] == '\n') || (filebuffer[i] == '\r')) && (in_quote)) {
                                in_escape = 0;
                                in_quote  = 0;
                                continue;
                            }
                            if (in_escape)
                                in_escape = 0;
                        }

                        if (in_looked_key) {
                            if ((filebuffer[i] == '=') && (!in_looked_value)) {
                                in_looked_value = 1;
                                if ((start_pos) && (i < filesize - 1)) {
                                    *start_pos = i;
                                    if (i < filesize - 1)
                                        (*start_pos)++;
                                }
                                continue;
                            }
                            if (in_looked_value) {
                                if (value_pos < nSize - 1) {
                                    if (value_pos)
                                        lpReturnedString[value_pos++] = filebuffer[i];
                                    else if ((filebuffer[i] != ' ') && (filebuffer[i] != '\t'))
                                        lpReturnedString[value_pos++] = filebuffer[i];
                                } else {
                                    lpReturnedString[value_pos++] = 0;
                                    if (end_pos)
                                        *end_pos = i;
                                    break;
                                }
                                continue;
                            }
                        }

                        if (in_looked_section) {
                            if (((filebuffer[i] >= '0') && (filebuffer[i] <= '9')) ||
                                ((filebuffer[i] >= 'a') && (filebuffer[i] <= 'z')) ||
                                ((filebuffer[i] >= 'A') && (filebuffer[i] <= 'Z')) ||
                                (filebuffer[i] == '_') || (filebuffer[i] == '(') ||
                                (filebuffer[i] == ')') || (filebuffer[i] == '.') ||
                                (filebuffer[i] == '-')) {
                                if (in_key == 0) {
                                    key_pos = 0;
                                    in_key  = 1;
                                }
                                key_name[key_pos++] = filebuffer[i];
                            } else {
                                if (in_key) {
                                    key_name[key_pos] = 0;
                                    if (!strcmp(key_name, lpKeyName)) {
                                        in_looked_key = 1;
                                        found         = 1;
                                    }
                                    in_key = 0;
                                    if (filebuffer[i] == '=')
                                        i--;
                                }
                            }
                            // TO DO ... sunt in sectiunea cautata ...
                        }
                    }
                    // in caz ca e ultima linie din fisier ...
                    if ((i == filesize) && (in_looked_value)) {
                        lpReturnedString[value_pos++] = 0;
                        if (end_pos)
                            *end_pos = i;
                    }
                } else
                    error = 1;
            } else
                error = 1;
        } else
            error = 1;
        if ((!start_pos) || (!end_pos) || (!section_start))
            fclose(in);
    } else
        error = 1;

    if ((error) || (!found)) {
        strncpy(lpReturnedString, lpDefault, nSize);
        if (nSize > 0)
            lpReturnedString[nSize - 1] = 0;
    }
    if (filebuffer) {
        delete[] filebuffer;
        filebuffer = 0;
    }
    return (intptr_t)in;
}

AnsiString GetKey(const char *ini_name, const char *section, const char *key, const char *def) {
    char value[4096];

    value[0] = 0;
    ConceptGetPrivateProfileString(section, key, def, value, 4096, ini_name);
    return AnsiString(value);
}

AnsiString GetDirectory() {
#ifdef _WIN32
    char buffer[4096];
    buffer[0] = 0;
    GetModuleFileName(NULL, buffer, 4096);
    for (int i = strlen(buffer) - 1; i >= 0; i--)
        if ((buffer[i] == '/') || (buffer[i] == '\\')) {
            buffer[i + 1] = 0;
            break;
        }
    return AnsiString(buffer);
#else
    return LINUX_PATH;
#endif
}

AnsiString SetWebDirectory(AnsiString temp) {
    char       *buffer;
    AnsiString temp2;

    if (temp.Length()) {
        buffer = temp.c_str();
        for (int i = strlen(buffer) - 1; i >= 0; i--)
            if ((buffer[i] == '/') || (buffer[i] == '\\')) {
                temp2         = (char *)buffer + i + 1;
                buffer[i + 1] = 0;
                break;
            }
        if ((buffer) && (buffer[0]))
            chdir(buffer);
    }
    return temp2;
}

AnsiString GetKeyPath(AnsiString *HOME_BASE, const char *path, const char *category, const char *key, const char *default_value) {
    AnsiString temp;

    temp = GetKey(path, category, key, default_value);
    if (temp[0] == '.')
        temp = *HOME_BASE + temp;
    return temp;
}

void SetEnvVar(const char *varname, const char *value) {
#ifdef _WIN32
    AnsiString my_str = varname;
    my_str += "=";
    my_str += value;
    _putenv(my_str.c_str());
#else
    setenv(varname, value, 1);
#endif
}

char *hex_to_string(char *str, char *ref, int max_len = 0x1FFF) {
    int len = strlen(str);

    if (len / 2 > max_len)
        return NULL;
    int           idx  = 0;
    unsigned char *res = (unsigned char *)ref;
    if ((len > 0) && (len % 2 == 0)) {
        for (int i = 0; i < len; i += 2) {
            unsigned char c1 = str[i];
            unsigned char c2 = str[i + 1];
            if ((c1 >= 'a') && (c1 <= 'f'))
                c1 = 10 + c1 - 'a';
            else
            if ((c1 >= 'A') && (c1 <= 'F'))
                c1 = 10 + c1 - 'A';
            else
            if ((c1 >= '0') && (c1 <= '9'))
                c1 -= '0';
            else
                return NULL;

            if ((c2 >= 'a') && (c2 <= 'f'))
                c2 = 10 + c2 - 'a';
            else
            if ((c2 >= 'A') && (c2 <= 'F'))
                c2 = 10 + c2 - 'A';
            else
            if ((c2 >= '0') && (c2 <= '9'))
                c2 -= '0';
            else
                return NULL;

            unsigned char c = c1 * 16 + c2;
            res[idx++] = c;
        }
    }
    res[idx] = 0;
    return ref;
}

int need_compilation(char *filename) {
    AnsiString accel_filename = filename;

    accel_filename += (char *)DEFAULT_BIN_EXTENSION;
    struct stat buf1, buf2;
    // if some error, report no need for compilation
    if (stat(filename, &buf1))
        return 0;

    if (stat(accel_filename.c_str(), &buf2))
        return 1;

    // last modification time don't match ... need recompilation ...
    if (buf1.st_mtime != buf2.st_mtime)
        return 1;

    return 0;
} 

void CheckPoint(int _status) {
    // nothing
}

int cas_main(int argc, char **argv) {
    if (argc < 10) {
        fprintf(stderr, "This program is used internaly by Concept Server and should not be instantiated from shell.\n");
        return -10;
    }
    char *arguments = argv[argc - 1];

    if (arguments)
        SetEnvVar("CONCEPT_ARGUMENTS", arguments);

    int        use_pools     = atoi_null(getenv("CONCEPT_UseSharedMemoryPool"));
#ifdef _WIN32
    WSAData wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    char *concept_root = getenv("CONCEPT_ROOT");
    if (concept_root)
        chdir(concept_root);
#endif
    int debug = 0;
    if ((argc >= 10) && (argv[0][1])) {
        debug = atoi_null(getenv("CONCEPT_DEBUG"));

        if (debug)
            SetEnvVar("CONCEPT_DEBUG", "-1");
    } else
        debug = atoi_null(argv[0]);

    char *filename = argv[6];
    SetEnvVar("CONCEPT_FILENAME", filename);
    SOCKET sock        = /*dup*/ ((SOCKET)atoi_null(argv[7]));
    char   *Include    = argv[8];
    char   *Library    = argv[9];
    char   *DEBUG_HOST = 0;
    int    DEBUG_PORT  = 2663;
    int    direct_pipe = atoi_null(argv[1]);
    int    pipein      = atoi_null(argv[2]);
    int    pipeout     = atoi_null(argv[3]);
    int    apid        = atoi_null(argv[4]);
    int    parent_apid = atoi_null(argv[5]);

    char *SERVER_PUBLIC_KEY  = 0;
    char *SERVER_PRIVATE_KEY = 0;
    char *CLIENT_PUBLIC_KEY  = 0;

    int  autocompile = 0;

    int secured = 0;

    AnsiString got_file = SetWebDirectory(filename);
    filename = got_file.c_str();

    AnsiString temp1;
    AnsiString temp2;
    AnsiString temp3;

    char spbk[8192];
    char sprk[8192];
    char cpbk[8192];

    SERVER_PUBLIC_KEY  = (argc > 10) && (argv[10][0]) ? hex_to_string(argv[10], spbk) : 0;
    SERVER_PRIVATE_KEY = (argc > 11) && (argv[11][0]) ? hex_to_string(argv[11], sprk) : 0;
    CLIENT_PUBLIC_KEY  = (argc > 12) && (argv[12][0]) ? hex_to_string(argv[12], cpbk) : 0;
    if ((SERVER_PRIVATE_KEY) && (CLIENT_PUBLIC_KEY))
        secured = 1;

    int size = -1;

    SetEnvVar("REMOTE_SECURED", secured ? "1" : "0");
    SetEnvVar("REMOTE_DEBUG", debug ? "1" : "0");

    if (use_pools) {
        size = Concept_CachedInit(filename);
        if (size < 0)
            fprintf(stderr, "Caching disabled - no valid compiled version for %s\n", filename);
        else
            fprintf(stderr, "Cache init (%s), computed size: %i\n", filename, size);
    }

    SetDirectPipe(direct_pipe);

    int res = Concept_Execute2(filename, Include, Library, (ForeignPrint)Print, sock, 0, 0, 0, SERVER_PUBLIC_KEY, SERVER_PRIVATE_KEY, CLIENT_PUBLIC_KEY, pipein, pipeout, apid, parent_apid, CheckPoint, 0);
    if (res) {
        switch (res) {
            case -1:
            case -2:
            case -3:
                fprintf(stderr, "Result: %i\n", res);
                break;
        }
    }
    if (size > 0)
        Concept_CachedDone(filename);

#ifdef _WIN32
    WSACleanup();
#endif
    return res;
}

int main(int argc, char **argv) {
    char       *filename = 0;
    AnsiString ftemp;
    HMODULE    hDLL      = 0;
    int        debug     = 0;
    AnsiString HOME_BASE = GetDirectory();

#ifdef _WIN32
    AnsiString INI_PATH = HOME_BASE + INI_FILE;
#endif

#ifdef _WIN32
    AnsiString Library = GetKeyPath(&HOME_BASE, INI_PATH, "Paths", "Library", "Library") + "\\";
    AnsiString Include = GetKeyPath(&HOME_BASE, INI_PATH, "Paths", "Include", "Include") + "\\";
#else
    AnsiString Include = GetKeyPath(&HOME_BASE, INI_PATH, "Paths", "Include", "Include") + "/";
    AnsiString Library = GetKeyPath(&HOME_BASE, INI_PATH, "Paths", "Library", "Library") + "/";
#endif
    int  autocompile  = GetKey(INI_PATH, "Run", "AutoCompile", "0").ToInt();
    int  arg_start    = 2;
    char *force_chdir = getenv("CONCEPT_FORCE_CHDIR");
    int  do_chdir      = 0;
    int  compile      = 0;
    int  err          = 0;
    if (force_chdir)
        do_chdir = atoi_null(force_chdir);

    if (argc >= 3) {
        filename = argv[2];
        for (int i = 1; i < argc; i++) {
            char *arg = argv[i];
            if (arg[0] == '-') {
                if (!strcmp(arg, "-debug")) {
                    debug = 1;
                    arg_start++;
                } else
                if (!strcmp(arg, "-chdir")) {
                    do_chdir = 1;
                    arg_start++;
                } else
                if (!strcmp(arg, "-mt")) {
                    fprintf(stderr, "-mt option is deprecated. Use workers instead.\n");
                    return -1;
                } else
                if ((!strcmp(arg, "-accel")) || (!strcmp(arg, "-compile")) || (!strcmp(arg, "-a"))) {
                    compile = 1;
                    arg_start++;
                } else
                if (!strcmp(arg, "-cas")) {
                    arg_start++;
                    return cas_main(argc - i, argv + i);
                } else {
                    fprintf(stderr, "Unknown option : %s\n",  arg);
                    return -1;
                }
            } else {
                filename = argv[i];
                break;
            }
        }
    } else
    if (argc == 2) {
        filename  = argv[1];
        arg_start = 2;
    } else {
        fprintf(stderr, COMPILER_COPYRIGHT "Usage: %s [-debug] [-chdir] [-compile|-accel|-a] filename [arguments]\nParameters:\n  -debug: runs application in debug mode\n  -chdir: runs application in its own directory instead of current\n  -compile/-accel/-a: compile the application or package\n", argv[0]);
        return -1;
    }

    if (compile) {
        fprintf(stdout, COMPILER_COPYRIGHT "Compiling ...\n");
        int start = clock();
        err = Concept_Compile(filename, Include, Library, (ForeignPrint)Print, 0, 0, 0, 0, 0, 0, 0, -1, -1, -1, -1);
        int elapsed = clock() - start;
        if (err == -3) {
            fprintf(stderr, "File not found or insufficient rights: '%s'\n", filename);
        } else {
            double sec = (double)elapsed / CLOCKS_PER_SEC;
            int    min = (long)sec / 60;
            int    scs = (long)sec % 60;
            if (min)
                fprintf(stdout, "... done in %i minute(s) and %i second(s)\n", min, scs);
            else
                fprintf(stdout, "... done in %.2f second(s)\n", sec);
        }
        return err;
    }
    if (do_chdir)
        SetWebDirectory(filename);

    SetArguments(argc - arg_start, &argv[arg_start]);
    // check for autocompile
    if ((!debug) && (autocompile) && (need_compilation(filename)))
        err = Concept_Compile(filename, Include, Library, (ForeignPrint)Print, 0, 0, 0, 0, 0, 0, 0, -1, -1, -1, -1);

    if (!err) {
        err = Concept_Execute(filename, Include, Library, (ForeignPrint)Print, 0, debug, (DEBUGGER_CALLBACK)DEBUGGER_TRAP, 0, 0, 0, 0, -1, -1, -1, -1, 0);
        if (err == -3)
            fprintf(stderr, "File not found or insufficient rights : %s\n", filename);
        else
            err = LastResult();
    }
    return err;
 }
#endif
