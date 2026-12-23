#ifndef __GCSTACK_H
#define __GCSTACK_H

// Objects and arrays can be nested to any depth (a linked list built through array
// members, for instance), so walking or releasing them must not recurse once per level.

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define GCSTACK_LOCAL        64

// delete_CompiledClass() and delete_Array() call each other for nested data. Past this
// depth the child is queued and released by the outermost call.
#define MAX_RELEASE_DEPTH    200

// Work list of pointers. The two low bits of a pooled or malloc'ed pointer are always
// zero, so they are used as tags.
struct PtrStack {
    uintptr_t *items;
    size_t    count;
    size_t    size;
    uintptr_t fixed[GCSTACK_LOCAL];

    PtrStack() {
        items = fixed;
        count = 0;
        size  = GCSTACK_LOCAL;
    }

    ~PtrStack() {
        if (items != fixed)
            free(items);
    }

    inline void Push(uintptr_t item) {
        if (count == size)
            Grow();
        items[count++] = item;
    }

    inline uintptr_t Pop() {
        return items[--count];
    }

    void Grow() {
        uintptr_t *grown = (uintptr_t *)malloc(size * 2 * sizeof(uintptr_t));
        if (!grown)
            abort();
        memcpy(grown, items, count * sizeof(uintptr_t));
        if (items != fixed)
            free(items);
        items = grown;
        size *= 2;
    }
};

#define GC_ITEM_ARRAY    1

// Returns false if the container was queued, to be released later by the outermost call.
// Every call that returns true must be followed by Release_Leave().
bool Release_Enter(uintptr_t item, intptr_t links, signed char *reachable);
void Release_Leave();
// True while objects or arrays are being released (finalizers run inside this).
bool Release_Active();

#endif // __GCSTACK_H
