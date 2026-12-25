#ifndef __COMPILEDCLASS_H
#define __COMPILEDCLASS_H

#include "ClassCode.h"
#include "ModuleLink.h"
#include "Array.h"
#include "ConceptPools.h"

#define GET_PIF(THIS_REF)    ((PIFAlizator *)((ClassPool *)(((uintptr_t)THIS_REF) - sizeof(struct CompiledClass) * THIS_REF->flags - POOL_OFFSET(ClassPool, POOL)))->PIF)

struct CompiledClass {
    VariableDATA **_CONTEXT;
    const ClassCode *_Class;
    INTEGER LINKS;
    signed char flags;
    signed char reachable;
    // used only while the slot is free: index of the next free slot of the pool (it fits in the padding)
    unsigned char next_free;
    // slot of _CONTEXT in its MembersBlock, MEMBERS_NO_SLOT if it was allocated with malloc
    unsigned char members_slot;
};

// The array with the members of an object (_CONTEXT) is small for most of the classes. Allocated one by one,
// a big part of the memory is lost on headers and alignment, so the small ones are kept in blocks, by size.
// PIFAlizator::MEMBERS_BLOCKS[count] has only the blocks with free slots.
#define MEMBERS_BLOCK_SLOTS    32
#define MEMBERS_NO_SLOT        0xFF

struct MembersBlock {
    MembersBlock  *NEXT;
    MembersBlock  *PREV;
    unsigned char COUNT;      // members in every slot
    unsigned char FREE_SLOTS;
    unsigned char FIRST_FREE; // a free slot has the index of the next one in its first byte
};

#define MEMBERS_SLOTS(BLOCK)            ((VariableDATA **)((BLOCK) + 1))
void CompiledClass_AllocMembers(struct CompiledClass *self, PIFAlizator *PIF, INTEGER count);
void CompiledClass_FreeMembers(struct CompiledClass *self, PIFAlizator *PIF);

void Garbage_Drain(struct PtrStack &work, void *PIF, GarbageCollector *__gc_obj, GarbageCollector *__gc_array, GarbageCollector *__gc_vars, signed char check_objects);
void CompiledClass__GO_GARBAGE(struct CompiledClass *self, void *PIF, GarbageCollector *__gc_obj, GarbageCollector *__gc_array, GarbageCollector *__gc_vars, signed char check_objects = -1);
const ClassCode *CompiledClass_GetClass(const struct CompiledClass *self);
VariableDATA **CompiledClass_GetContext(const struct CompiledClass *self);
VariableDATA *CompiledClass_CreateVariable(struct CompiledClass *self, INTEGER reloc, ClassMember *CM, VariableDATA *CONTAINER = NULL);
const char *CompiledClass_GetClassName(const struct CompiledClass *self);
struct CompiledClass *new_CompiledClass(void *PIF, const ClassCode *CC);
int CompiledClass_Destroy(struct CompiledClass *self, PIFAlizator *PIF, SCStack *STACK_TRACE = NULL);
int CompiledClass_HasDestructor(const struct CompiledClass *self);
void CompiledClass_UnlinkObjects(struct CompiledClass *self);
void delete_CompiledClass(struct CompiledClass *self, SCStack *STACK_TRACE = NULL);

typedef struct {
    CompiledClass POOL[OBJECT_POOL_BLOCK_SIZE];
    void          *NEXT;
    void          *PREV;
    void          *PIF;
    unsigned char POOL_VARS;
    unsigned char FIRST_VAR; // first free slot, OBJECT_POOL_BLOCK_SIZE if none
} ClassPool;
#endif // __COMPILEDCLASS_H

