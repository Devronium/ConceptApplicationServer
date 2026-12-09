//------------ standard header -----------------------------------//
#include "stdlibrary.h"
//------------ end of standard header ----------------------------//
#include "library.h"
#include "pointer_list.h"
#include <stdlib.h>
extern "C" {
    #include "fulltext.h"
}

DEFINE_LIST(fulltext_list);
//---------------------------------------------------------------------------
CONCEPT_DLL_API ON_CREATE_CONTEXT MANAGEMENT_PARAMETERS {
    DEFINE_SCONSTANT("FULLTEXT_REOPEN", "1");
    DEFINE_SCONSTANT("FULLTEXT_NOSYNC", "2");
    DEFINE_SCONSTANT("FULLTEXT_UPDATE_OR_ADD", "4");

    return 0;
}
//---------------------------------------------------------------------------
CONCEPT_DLL_API ON_DESTROY_CONTEXT MANAGEMENT_PARAMETERS {
    if (!HANDLER) {
        DEINIT_LIST(fulltext_list);
    }
    return 0;
}
//---------------------------------------------------------------------------
CONCEPT_FUNCTION_IMPL_MINMAX_PARAMS(fulltext_open, 1, 3)
    T_STRING(fulltext_open, 0);

    const char *language = NULL;// "none";
    int flags = 0;

    if (PARAMETERS_COUNT > 1) {
        T_STRING(fulltext_open, 1);
        language = PARAM(1);
        if ((language) && (!language[0]))
            language = NULL;
    }

    if (PARAMETERS_COUNT > 2) {
        T_NUMBER(fulltext_open, 2);
        flags = PARAM_INT(2);
    }

    fulltext *ft = fulltext_new(PARAM(0), language, flags);

    RETURN_NUMBER(MAP_POINTER(fulltext_list, ft, PARAMETERS->HANDLER));
END_IMPL
//---------------------------------------------------------------------------
CONCEPT_FUNCTION_IMPL(fulltext_add, 3);
    T_HANDLE(fulltext_add, 0)
    T_STRING(fulltext_add, 1)
    T_STRING(fulltext_add, 2)

    fulltext *ft= (fulltext *)GET_POINTER(fulltext_list, (SYS_INT)PARAM(0), PARAMETERS->HANDLER);
    if (!ft)
        return (void *)"fulltext_add: fulltext handle is not valid";

    int err = fulltext_add(ft, PARAM(1), PARAM(2));

    RETURN_NUMBER(err);
END_IMPL
//---------------------------------------------------------------------------
CONCEPT_FUNCTION_IMPL(fulltext_remove, 2);
    T_HANDLE(fulltext_remove, 0)
    T_STRING(fulltext_remove, 1)

    fulltext *ft= (fulltext *)GET_POINTER(fulltext_list, (SYS_INT)PARAM(0), PARAMETERS->HANDLER);
    if (!ft)
        return (void *)"fulltext_remove: fulltext handle is not valid";

    int err = fulltext_remove(ft, PARAM(1));

    RETURN_NUMBER(err);
END_IMPL
//---------------------------------------------------------------------------
CONCEPT_FUNCTION_IMPL(fulltext_flush, 1);
    T_HANDLE(fulltext_flush, 0)

    fulltext *ft= (fulltext *)GET_POINTER(fulltext_list, (SYS_INT)PARAM(0), PARAMETERS->HANDLER);
    if (!ft)
        return (void *)"fulltext_flush: fulltext handle is not valid";

    int err = fulltext_flush(ft);

    RETURN_NUMBER(err);
END_IMPL
//---------------------------------------------------------------------------
CONCEPT_FUNCTION_IMPL(fulltext_close, 1);
    T_NUMBER(fulltext_close, 0)

    fulltext *ft= (fulltext *)GET_POINTER(fulltext_list, (SYS_INT)PARAM(0), PARAMETERS->HANDLER);
    if (ft) {
        fulltext_free(ft);
    }

    SET_NUMBER(0, 0)
END_IMPL
//---------------------------------------------------------------------------
CONCEPT_FUNCTION_IMPL_MINMAX_PARAMS(fulltext_search, 2, 5);
    T_HANDLE(fulltext_search, 0)
    T_STRING(fulltext_search, 1)

    uint64_t start = 0;
    uint64_t len = 100;

    if (PARAMETERS_COUNT > 2) {
        T_NUMBER(fulltext_search, 2);
        if (PARAM(2) > 0)
            start = (uint64_t)PARAM(2);
    }

    if (PARAMETERS_COUNT > 3) {
        T_NUMBER(fulltext_search, 3);
        if (PARAM(3) > 0)
            len = (uint64_t)PARAM(3);
    }

    fulltext *ft= (fulltext *)GET_POINTER(fulltext_list, (SYS_INT)PARAM(0), PARAMETERS->HANDLER);
    if (!ft)
        return (void *)"fulltext_search: fulltext handle is not valid";

    CREATE_ARRAY(RESULT);

    fulltext_results *documents = fulltext_search(ft, PARAM(1), start, len);
    if (documents) {
        if (PARAMETERS_COUNT > 4)
            SET_NUMBER(4, documents->total);

        for (size_t i = 0; i < documents->count; i ++)
            Invoke(INVOKE_SET_ARRAY_ELEMENT, RESULT, (INTEGER)i, VARIABLE_STRING, documents->keys[i], (NUMBER)0);

        fulltext_results_free(documents);
    } else {
        if (PARAMETERS_COUNT > 4) {
            SET_NUMBER(4, 0);
        }
    }
END_IMPL
//---------------------------------------------------------------------------
CONCEPT_FUNCTION_IMPL(fulltext_optimize, 1);
    T_HANDLE(fulltext_optimize, 0)

    fulltext *ft= (fulltext *)GET_POINTER(fulltext_list, (SYS_INT)PARAM(0), PARAMETERS->HANDLER);
    if (!ft)
        return (void *)"fulltext_optimize: fulltext handle is not valid";

    int err = fulltext_optimize(ft);

    RETURN_NUMBER(err);
END_IMPL
//---------------------------------------------------------------------------
CONCEPT_FUNCTION_IMPL(fulltext_set_memory_limit, 2);
    T_HANDLE(fulltext_set_memory_limit, 0)
    T_NUMBER(fulltext_set_memory_limit, 1)

    fulltext *ft= (fulltext *)GET_POINTER(fulltext_list, (SYS_INT)PARAM(0), PARAMETERS->HANDLER);
    if (!ft)
        return (void *)"fulltext_set_memory_limit: fulltext handle is not valid";

    fulltext_set_memory_limit(ft, PARAM_INT(1));

    RETURN_NUMBER(0);
END_IMPL
//---------------------------------------------------------------------------
