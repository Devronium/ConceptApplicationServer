#include "CompiledClass.h"
#include "ClassMember.h"
#include "ConceptInterpreter.h"
#include "GCStack.h"

POOLED_IMPLEMENTATION(CompiledClass)

void CompiledClass_AllocMembers(struct CompiledClass *self, PIFAlizator *PIF, INTEGER count) {
#ifndef SIMPLE_MULTI_THREADING
    if (count <= MEMBERS_MAX_POOLED) {
        MembersBlock *BLOCK = (MembersBlock *)PIF->MEMBERS_BLOCKS[count];
        if (!BLOCK) {
            BLOCK = (MembersBlock *)OBJECT_MALLOC(PIF, sizeof(MembersBlock) + sizeof(VariableDATA *) * count * MEMBERS_BLOCK_SLOTS);
            BLOCK->NEXT       = NULL;
            BLOCK->PREV       = NULL;
            BLOCK->COUNT      = count;
            BLOCK->FREE_SLOTS = MEMBERS_BLOCK_SLOTS;
            BLOCK->FIRST_FREE = 0;
            VariableDATA **slot = MEMBERS_SLOTS(BLOCK);
            for (int i = 0; i < MEMBERS_BLOCK_SLOTS; i++, slot += count)
                *(unsigned char *)slot = i + 1;
            PIF->MEMBERS_BLOCKS[count] = BLOCK;
        }
        int           index = BLOCK->FIRST_FREE;
        VariableDATA  **slot = MEMBERS_SLOTS(BLOCK) + index * count;
        BLOCK->FIRST_FREE   = *(unsigned char *)slot;
        self->_CONTEXT      = slot;
        self->members_slot  = index;
        if (!--BLOCK->FREE_SLOTS) {
            // full: out of the list
            MembersBlock *NEXT = BLOCK->NEXT;
            PIF->MEMBERS_BLOCKS[count] = NEXT;
            if (NEXT)
                NEXT->PREV = NULL;
        }
        return;
    }
#endif
    self->_CONTEXT     = (VariableDATA **)FAST_MALLOC(PIF, sizeof(VariableDATA *) * count);
    self->members_slot = MEMBERS_NO_SLOT;
}

void CompiledClass_FreeMembers(struct CompiledClass *self, PIFAlizator *PIF) {
    VariableDATA **slot = self->_CONTEXT;
    if (!slot)
        return;
#ifndef SIMPLE_MULTI_THREADING
    if (self->members_slot != MEMBERS_NO_SLOT) {
        int          index  = self->members_slot;
        int          count  = self->_Class->DataMembersCount;
        MembersBlock *BLOCK = (MembersBlock *)(slot - index * count) - 1;
        *(unsigned char *)slot = BLOCK->FIRST_FREE;
        BLOCK->FIRST_FREE      = index;
        if (!BLOCK->FREE_SLOTS++) {
            // it was full: back in the list
            MembersBlock *NEXT = (MembersBlock *)PIF->MEMBERS_BLOCKS[count];
            BLOCK->PREV = NULL;
            BLOCK->NEXT = NEXT;
            if (NEXT)
                NEXT->PREV = BLOCK;
            PIF->MEMBERS_BLOCKS[count] = BLOCK;
        } else
        if ((BLOCK->FREE_SLOTS == MEMBERS_BLOCK_SLOTS) && ((BLOCK->NEXT) || (BLOCK->PREV))) {
            // empty, and it is not the only one with free slots
            if (BLOCK->PREV)
                BLOCK->PREV->NEXT = BLOCK->NEXT;
            else
                PIF->MEMBERS_BLOCKS[count] = BLOCK->NEXT;
            if (BLOCK->NEXT)
                BLOCK->NEXT->PREV = BLOCK->PREV;
            OBJECT_FREE(PIF, BLOCK);
        }
        return;
    }
#endif
    FAST_FREE(PIF, slot);
}

struct CompiledClass *new_CompiledClass(void *PIF, const ClassCode *CC) {
    if (((PIFAlizator *)PIF)->in_gc) {
        AnsiException *Exc = new AnsiException(ERR639, 0, 639, "", CC->_DEBUG_INFO_FILENAME, CC->NAME, "");
        ((PIFAlizator *)PIF)->AcknoledgeRunTimeError(NULL, Exc);
        return NULL;
    }
    CompiledClass *self = (struct CompiledClass *)AllocClassObject(PIF);
    self->_Class   = CC;
    self->_CONTEXT = 0;
    self->LINKS    = 1;
    //---------------------------------
    INTEGER Count = self->_Class->DataMembersCount;
    if (Count) {
        CompiledClass_AllocMembers(self, (PIFAlizator *)PIF, Count);
        for (INTEGER i = 0; i < Count; i++)
            self->_CONTEXT[i] = 0;
    }
    return self;
}

VariableDATA *CompiledClass_CreateVariable(struct CompiledClass *self, INTEGER reloc, ClassMember *CM, VariableDATA *CONTAINER) {
    VariableDATA *_CONTEXT_i = self->_CONTEXT[reloc];

    if (!_CONTEXT_i) {
        if ((CM) && (!CM->IS_FUNCTION)) {
            PIFAlizator *PIF = GET_PIF(self);
            if (CONTAINER) {
                _CONTEXT_i = CONTAINER;
                CLASS_CHECK(CONTAINER, NULL);
                CONTAINER->LINKS++;
            } else {
                _CONTEXT_i        = (VariableDATA *)VAR_ALLOC(PIF);
                // ensure no "garbage" gets to the garbage collector in AllocArray
                _CONTEXT_i->TYPE  = VARIABLE_NUMBER;
                _CONTEXT_i->LINKS = 1;
            }
            self->_CONTEXT[reloc] = _CONTEXT_i;
            if (CM->VD) {
                if (CM->VD->TYPE == VARIABLE_ARRAY) {
                    _CONTEXT_i->CLASS_DATA = new_Array(PIF);
                } else
                if (CM->VD->TYPE == VARIABLE_STRING) {
                    NEW_CONCEPT_STRING_BUFFER(_CONTEXT_i, CM->VD->value.c_str(), CM->VD->value.Length());
                } else
                    _CONTEXT_i->NUMBER_DATA = CM->VD->nValue;

                _CONTEXT_i->TYPE = CM->VD->TYPE;

                _CONTEXT_i->IS_PROPERTY_RESULT = 0;
            } else {
                _CONTEXT_i->NUMBER_DATA        = 0;
                _CONTEXT_i->TYPE               = VARIABLE_NUMBER;
                _CONTEXT_i->IS_PROPERTY_RESULT = 0;
            }
        }
    }
    return _CONTEXT_i;
}

const char *CompiledClass_GetClassName(const struct CompiledClass *self) {
    if (self->_Class) {
        return self->_Class->NAME.c_str();
    }
    return NULL_STRING;
}

// Handles one object of a garbage graph. Nested objects and arrays are added to 'work'.
static void CompiledClass_ScanGarbage(struct CompiledClass *CC, GarbageCollector *__gc_obj, GarbageCollector *__gc_array, GarbageCollector *__gc_vars, signed char check_objects, PtrStack &work) {
    if (CC->LINKS < 0)
        return;

    const bool all = (check_objects == -1);

    CC->LINKS++;

    // more efficient than calling CallAllDestructors, but it crashes with some cyclic object references
    // if (CC->_Class->DESTRUCTOR)
    //    CompiledClass_Destroy(CC, (PIFAlizator *)PIF);

    // CC->LINKS = -1;

    VariableDATA **ctx = CC->_CONTEXT;
    if (!ctx)
        return;

    const int count = CC->_Class->DataMembersCount;
    for (int i = 0; i < count; i++) {
        VariableDATA *Var = ctx[i];
        if (!Var)
            continue;

        if (all) {
            Var->LINKS++;
            __gc_vars->Reference(Var);
        } else {
            if (Var->LINKS <= 1)
                __gc_vars->Reference(Var);
            else
                Var->LINKS--;
        }

        void *VD_DATA = Var->CLASS_DATA;
        if (!VD_DATA)
            continue;

        const int vtype = Var->TYPE;
        if ((vtype == VARIABLE_CLASS) || (vtype == VARIABLE_DELEGATE)) {
            void *CLASS_DATA = VD_DATA;
            if (vtype == VARIABLE_DELEGATE) {
                CLASS_DATA = delegate_Class(VD_DATA);
                free_Delegate(VD_DATA);
                Var->CLASS_DATA = NULL;
            }
            CompiledClass *CC2 = (struct CompiledClass *)CLASS_DATA;
            if (CC2->LINKS >= 0) {
                if (all || ((CC2->reachable & check_objects) != check_objects)) {
                    if (!all)
                        CC2->reachable = check_objects;
                    if (!__gc_obj->IsReferenced(CC2)) {
                        __gc_obj->Reference(CC2);
                        if (CC2->_CONTEXT)
                            work.Push((uintptr_t)CC2);
                    }
                } else {
                    RESET_VARIABLE(Var, NULL);
                }
            }
            Var->NUMBER_DATA = 0;
            Var->TYPE = VARIABLE_NUMBER;
        } else
        if (vtype == VARIABLE_ARRAY) {
            struct Array *arr = (struct Array *)VD_DATA;
            if (all || ((arr->reachable & check_objects) != check_objects)) {
                if (!all)
                    arr->reachable = check_objects;
                if (!__gc_array->IsReferenced(VD_DATA)) {
                    __gc_array->Reference(VD_DATA);
                    work.Push((uintptr_t)arr | GC_ITEM_ARRAY);
                    // ensure never visited again
                    Var->NUMBER_DATA = 0;
                    Var->TYPE = VARIABLE_NUMBER;
                }
            } else {
                RESET_VARIABLE(Var, NULL);
            }
        }
    }
}

void Garbage_Drain(PtrStack &work, void *PIF, GarbageCollector *__gc_obj, GarbageCollector *__gc_array, GarbageCollector *__gc_vars, signed char check_objects) {
    while (work.count) {
        uintptr_t item = work.Pop();
        if (item & GC_ITEM_ARRAY)
            Array_ScanGarbage((struct Array *)(item & ~(uintptr_t)GC_ITEM_ARRAY), PIF, __gc_obj, __gc_array, __gc_vars, check_objects, 0, work);
        else
            CompiledClass_ScanGarbage((struct CompiledClass *)item, __gc_obj, __gc_array, __gc_vars, check_objects, work);
    }
}

void CompiledClass__GO_GARBAGE(struct CompiledClass *self, void *PIF, GarbageCollector *__gc_obj, GarbageCollector *__gc_array, GarbageCollector *__gc_vars, signed char check_objects) {
    if (self->LINKS < 0)
        return;

    // ensure is not deleted
    self->LINKS++;

    PtrStack work;
    CompiledClass_ScanGarbage(self, __gc_obj, __gc_array, __gc_vars, check_objects, work);
    Garbage_Drain(work, PIF, __gc_obj, __gc_array, __gc_vars, check_objects);
}

const ClassCode *CompiledClass_GetClass(const struct CompiledClass *self) {
    return self->_Class;
}

VariableDATA **CompiledClass_GetContext(const struct CompiledClass *self) {
    return self->_CONTEXT;
}

int CompiledClass_Destroy(struct CompiledClass *self, PIFAlizator *PIF, SCStack *STACK_TRACE) {
    if (self->LINKS < 0)
        return 0;

    self->LINKS ++;
    VariableDATA *THROW_DATA = 0;

    INTEGER original_links = self->LINKS;

    STACK(STACK_TRACE, self->_Class->DESTRUCTOR_MEMBER->_DEBUG_STARTLINE)
    char skip_reachability = PIF->skip_reachability;
    PIF->skip_reachability = 1;
    VariableDATA * RESULT = self->_Class->DESTRUCTOR_MEMBER->Execute(PIF, self->_Class->CLSID, self, 0, self->_CONTEXT, THROW_DATA, STACK_TRACE, NULL, 0);
    UNSTACK;
    if (RESULT) {
        FREE_VARIABLE(RESULT, STACK_TRACE);
    }

    // avoid double deleting of the class !!!
    if (THROW_DATA) {
        FREE_VARIABLE(THROW_DATA, STACK_TRACE);
        AnsiException *Exc = new AnsiException(ERR635, 0, 635, "", self->_Class->_DEBUG_INFO_FILENAME, self->_Class->NAME, self->_Class->DESTRUCTOR_MEMBER->NAME);
        PIF->AcknoledgeRunTimeError(STACK_TRACE, Exc);
    }
    PIF->skip_reachability = skip_reachability;
    if ((original_links != self->LINKS) && (self->LINKS > 1)) {
        AnsiException *Exc = new AnsiException(ERR638, 0, 638, "", self->_Class->_DEBUG_INFO_FILENAME, self->_Class->NAME, self->_Class->DESTRUCTOR_MEMBER->NAME);
        PIF->AcknoledgeRunTimeError(STACK_TRACE, Exc);
        self->LINKS --;

        // disable destructor for increasing reference count
        // ((ClassCode *)self->_Class)->DESTRUCTOR = 0;
        // ((ClassCode *)self->_Class)->DESTRUCTOR_MEMBER = NULL;
        return -1;
    } else
        self->LINKS = -1;
    return 1;
}

int CompiledClass_HasDestructor(const struct CompiledClass *self) {
    if (self->LINKS < 0) {
        return 0;
    }

    if (self->_Class->DESTRUCTOR) {
        return 1;
    }

    return 0;
}

void CompiledClass_UnlinkObjects(struct CompiledClass *self) {
    if (self->LINKS < 0) {
        return;
    }
    self->LINKS = -1;

    INTEGER Count = self->_Class->DataMembersCount;

    for (INTEGER i = 0; i < Count; i++) {
        VariableDATA *_CONTEXT_i = self->_CONTEXT [i];
        if (_CONTEXT_i) {
            // delete no object ! ... it's the garbage collector's job
            if (_CONTEXT_i->CLASS_DATA) {
                FREE_VARIABLE_NO_OBJECTS(_CONTEXT_i);
            }
        }
    }

    CompiledClass_FreeMembers(self, GET_PIF(self));
    self->_CONTEXT = 0;
}

static void CompiledClass_Release(struct CompiledClass *self, SCStack *STACK_TRACE) {
    if (self->LINKS < 0) {
        FreeClassObject(self);
        return;
    }

    PIFAlizator *PIF          = GET_PIF(self);
    if (self->_Class->DESTRUCTOR) {
        INTEGER old_links = self->LINKS;
#ifndef SIMPLE_MULTI_THREADING
        if (!STACK_TRACE)
            STACK_TRACE = PIF->GetStackTrace();
#endif
        if (CompiledClass_Destroy(self, PIF, STACK_TRACE) < 0) {
            // runtime error - class reference count increased while calling destructor;
            return;
        }
    }

    self->LINKS = -1;
    INTEGER       Count       = self->_Class->DataMembersCount;
    CompiledClass **toInspect = NULL;
    unsigned int  inspectSize = 0;
    unsigned int  inspectPos  = 0;
    for (INTEGER i = 0; i < Count; i++) {
        VariableDATA *_CONTEXT_i = self->_CONTEXT [i];
        if (_CONTEXT_i) {
            //=======================================//
            if ((_CONTEXT_i->CLASS_DATA == self) && (_CONTEXT_i->TYPE == VARIABLE_CLASS)) {
                _CONTEXT_i->TYPE       = VARIABLE_NUMBER;
                _CONTEXT_i->CLASS_DATA = 0;
            }
            if ((_CONTEXT_i->TYPE == VARIABLE_DELEGATE) && (delegate_Class(_CONTEXT_i->CLASS_DATA) == self)) {
                free_Delegate(_CONTEXT_i->CLASS_DATA);
                _CONTEXT_i->TYPE       = VARIABLE_NUMBER;
                _CONTEXT_i->CLASS_DATA = 0;
            }
            //=======================================//
#ifdef USE_RECURSIVE_MARKINGS
            FREE_VARIABLE(_CONTEXT_i, STACK_TRACE);
#else
            _CONTEXT_i->LINKS--;
            if (!_CONTEXT_i->LINKS) {
                if (_CONTEXT_i->CLASS_DATA) {
                    if (_CONTEXT_i->TYPE == VARIABLE_STRING) {
                        plainstring_delete((struct plainstring *)_CONTEXT_i->CLASS_DATA);
                    } else
                    if ((_CONTEXT_i->TYPE == VARIABLE_CLASS) || (_CONTEXT_i->TYPE == VARIABLE_DELEGATE)) {
                        void *CLASS_DATA = _CONTEXT_i->CLASS_DATA;
                        if (_CONTEXT_i->TYPE == VARIABLE_DELEGATE) {
                            CLASS_DATA = delegate_Class(CLASS_DATA);
                            free_Delegate(_CONTEXT_i->CLASS_DATA);
                            _CONTEXT_i->CLASS_DATA = NULL;
                        }
                        if (!--((struct CompiledClass *)CLASS_DATA)->LINKS) {
                            if (inspectPos >= inspectSize) {
                                inspectSize += INSPECT_INCREMENT;
                                toInspect    = (CompiledClass **)FAST_REALLOC(PIF, toInspect, sizeof(struct CompiledClass *) * inspectSize);
                            }
                            toInspect[inspectPos++] = (struct CompiledClass *)CLASS_DATA;
                        }
                    } else
                    if (_CONTEXT_i->TYPE == VARIABLE_ARRAY) {
                        if (!--((struct Array *)_CONTEXT_i->CLASS_DATA)->LINKS)
                            delete_Array((struct Array *)_CONTEXT_i->CLASS_DATA);
                    }
                }
                VAR_FREE(_CONTEXT_i);
            }
#endif
        }
    }
    CompiledClass_FreeMembers(self, PIF);
#ifndef USE_RECURSIVE_MARKINGS
    if (inspectPos) {
        for (unsigned int j = 0; j < inspectPos; j++) {
            CompiledClass *obj = toInspect[j];
            if (CompiledClass_HasDestructor(obj)) {
                obj->LINKS = 2;
                CompiledClass_Destroy(obj, PIF);
            }
            obj->LINKS = -1;
            if (obj->_CONTEXT) {
                INTEGER Count = obj->_Class->DataMembersCount;
                for (INTEGER i = 0; i < Count; i++) {
                    VariableDATA *_CONTEXT_i = obj->_CONTEXT [i];
                    if (_CONTEXT_i) {
                        //=======================================//
                        if ((_CONTEXT_i->CLASS_DATA == obj) && (_CONTEXT_i->TYPE == VARIABLE_CLASS)) {
                            _CONTEXT_i->TYPE       = VARIABLE_NUMBER;
                            _CONTEXT_i->CLASS_DATA = 0;
                        }
                        if ((_CONTEXT_i->TYPE == VARIABLE_DELEGATE) && (delegate_Class(_CONTEXT_i->CLASS_DATA) == obj)) {
                            free_Delegate(_CONTEXT_i->CLASS_DATA);
                            _CONTEXT_i->TYPE       = VARIABLE_NUMBER;
                            _CONTEXT_i->CLASS_DATA = 0;
                        }
                        //=======================================//
                        _CONTEXT_i->LINKS--;
                        if (!_CONTEXT_i->LINKS) {
                            if (_CONTEXT_i->CLASS_DATA) {
                                if (_CONTEXT_i->TYPE == VARIABLE_STRING) {
                                    plainstring_delete((struct plainstring *)_CONTEXT_i->CLASS_DATA);
                                } else
                                if ((_CONTEXT_i->TYPE == VARIABLE_CLASS) || (_CONTEXT_i->TYPE == VARIABLE_DELEGATE)) {
                                    void *CLASS_DATA = _CONTEXT_i->CLASS_DATA;
                                    if (_CONTEXT_i->TYPE == VARIABLE_DELEGATE) {
                                        CLASS_DATA = delegate_Class(CLASS_DATA);
                                        free_Delegate(_CONTEXT_i->CLASS_DATA);
                                        _CONTEXT_i->CLASS_DATA = NULL;
                                    }
                                    if (!--((struct CompiledClass *)CLASS_DATA)->LINKS) {
                                        if (inspectPos >= inspectSize) {
                                            if (inspectSize < 0xFFFF)
                                                inspectSize += INSPECT_INCREMENT;
                                            else
                                                inspectSize += inspectSize/2;
                                            toInspect = (CompiledClass **)FAST_REALLOC(PIF, toInspect, sizeof(struct CompiledClass *) * inspectSize);
                                        }
                                        toInspect[inspectPos++] = (struct CompiledClass *)CLASS_DATA;
                                    }
                                } else
                                if (_CONTEXT_i->TYPE == VARIABLE_ARRAY) {
                                    if (!--((struct Array *)_CONTEXT_i->CLASS_DATA)->LINKS)
                                        delete_Array((struct Array *)_CONTEXT_i->CLASS_DATA);
                                }
                            }
                            VAR_FREE(_CONTEXT_i);
                        }
                    }
                }
                CompiledClass_FreeMembers(obj, PIF);
                obj->_CONTEXT = NULL;
            }
            FreeClassObject(obj);
        }
        FAST_FREE(PIF, toInspect);
    }
#endif
    FreeClassObject(self);
}

#ifdef _MSC_VER
 #define RELEASE_TLS    __declspec(thread)
#else
 #define RELEASE_TLS    __thread
#endif

static RELEASE_TLS int      release_depth  = 0;
static RELEASE_TLS PtrStack *release_queue = NULL;

bool Release_Enter(uintptr_t item, intptr_t links, signed char *reachable) {
    // links < 0: the garbage collector is freeing it, which does not recurse
    if ((release_depth >= MAX_RELEASE_DEPTH) && (links >= 0)) {
        if (!release_queue)
            release_queue = new PtrStack();
        // lock it, so that a collection triggered meanwhile leaves it alone
        *reachable |= 0x1C;
        release_queue->Push(item);
        return false;
    }
    release_depth++;
    return true;
}

void Release_Leave() {
    if ((release_depth == 1) && (release_queue)) {
        // queued containers are released from here, a shallow point of the C stack
        while (release_queue->count) {
            uintptr_t item = release_queue->Pop();
            if (item & GC_ITEM_ARRAY) {
                struct Array *arr = (struct Array *)(item & ~(uintptr_t)GC_ITEM_ARRAY);
                arr->reachable &= ~0x1C;
                delete_Array(arr);
            } else {
                struct CompiledClass *CC = (struct CompiledClass *)item;
                CC->reachable &= ~0x1C;
                delete_CompiledClass(CC);
            }
        }
        delete release_queue;
        release_queue = NULL;
    }
    release_depth--;
}

bool Release_Active() {
    return release_depth > 0;
}

void delete_CompiledClass(struct CompiledClass *self, SCStack *STACK_TRACE) {
    if (!Release_Enter((uintptr_t)self, self->LINKS, &self->reachable))
        return;
    CompiledClass_Release(self, STACK_TRACE);
    Release_Leave();
}
